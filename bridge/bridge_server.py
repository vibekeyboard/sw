#!/usr/bin/env python3
"""VibeKeyboard Bridge Server — USB CDC communication with ESP32-S2 device.

Connects to remote-control-server via WebSocket to receive real-time Claude Code
session events, then forwards filtered tool activity and mode changes to the
keyboard device over USB CDC serial.

Supports multiple concurrent sessions with independent WebSocket connections.
"""

import argparse
import asyncio
import json
import queue
import sys
import threading

import serial
import serial.tools.list_ports

ESPRESSIF_VID = 0x303A
SESSION_POLL_INTERVAL = 10  # seconds


class BridgeServer:
    def __init__(self, port=None, baudrate=115200):
        self.port = port
        self.baudrate = baudrate
        self.ser = None
        self._write_queue = queue.Queue(maxsize=64)
        self._writer_thread = None

    def connect(self):
        if self.port:
            # User-specified port: use directly, warn if handshake fails
            self.ser = serial.Serial(self.port, self.baudrate, timeout=1, write_timeout=2)
            if not self._handshake():
                print(f"Warning: No handshake response from {self.port}, continuing anyway")
            else:
                print(f"Connected to VibeKeyboard on {self.port}")
        else:
            # Auto-detect: try each candidate with handshake
            candidates = self._find_candidates()
            for port_info in candidates:
                print(f"  Trying {port_info.device}...")
                try:
                    self.ser = serial.Serial(port_info.device, self.baudrate,
                                             timeout=1, write_timeout=2)
                except serial.SerialException as e:
                    print(f"    Failed to open: {e}")
                    continue
                if self._handshake():
                    print(f"Connected to VibeKeyboard on {port_info.device}")
                    break
                print(f"    No handshake response")
                self.ser.close()
                self.ser = None
            else:
                print("No VibeKeyboard device responded. Available Espressif ports:")
                for p in candidates:
                    print(f"  {p.device}: {p.description}")
                sys.exit(1)

        self._writer_thread = threading.Thread(target=self._writer_loop, daemon=True)
        self._writer_thread.start()

    def disconnect(self):
        if self._writer_thread:
            self._write_queue.put(None)
            self._writer_thread.join(timeout=3)
        if self.ser and self.ser.is_open:
            self.ser.close()
            print("Disconnected")

    def send_tool_activity(self, sid, badge_color, toolname, tool_args, tool_results=None):
        msg = {
            "cmd": "tool",
            "sid": sid,
            "color": badge_color,
            "name": toolname,
            "args": tool_args,
            "results": tool_results or [],
        }
        self._send_json(msg)

    def send_led(self, led_id, r, g, b):
        self._send_json({"cmd": "led", "id": led_id, "r": r, "g": g, "b": b})

    def send_message(self, sid, text, color="FFFFFF", bg=None):
        msg = {"cmd": "msg", "sid": sid, "text": text, "color": color}
        if bg:
            msg["bg"] = bg
        self._send_json(msg)

    def send_sessions(self, session_list):
        """Send session list to device.
        session_list: [{"sid": "...", "name": "..."}, ...]
        """
        self._send_json({"cmd": "sessions", "list": session_list})

    def send_mode(self, sid, mode):
        """mode: 'plan' / 'bypass' / 'accept' / 'none'"""
        self._send_json({"cmd": "mode", "sid": sid, "mode": mode})

    def send_ask_multi(self, sid, rid, questions):
        """Send all questions at once.
        questions: [{"q": "...", "opts": [...], "multi": bool}, ...]
        """
        self._send_json({
            "cmd": "ask",
            "sid": sid,
            "rid": rid,
            "questions": questions,
        })

    def send_permission(self, sid, rid, tool_name, tool_summary):
        """Send permission request to device."""
        self._send_json({
            "cmd": "perm",
            "sid": sid,
            "rid": rid,
            "tool": tool_name,
            "args": tool_summary,
        })

    def _send_json(self, obj):
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        try:
            self._write_queue.put_nowait(line.encode("utf-8"))
        except queue.Full:
            print(f"  Write queue full, dropping: {line[:40]}...")

    def _writer_loop(self):
        CHUNK = 64
        while True:
            data = self._write_queue.get()
            if data is None:
                break
            try:
                for off in range(0, len(data), CHUNK):
                    self.ser.write(data[off:off + CHUNK])
                self.ser.flush()
            except serial.SerialTimeoutException:
                print(f"  Serial write timeout ({len(data)}B)")
            except Exception as e:
                print(f"  Serial write error: {e}")

    def _handshake(self, timeout=3.0):
        """Send ping, wait for pong. Returns True if VibeKeyboard responded."""
        import time
        # Wait for USB settle + set DTR/RTS to notify device
        time.sleep(0.5)
        self.ser.dtr = True
        self.ser.rts = True
        time.sleep(0.1)
        self.ser.reset_input_buffer()

        # Try up to 3 pings, 1s timeout each
        for attempt in range(3):
            self.ser.write(b'{"cmd":"ping"}\n')
            self.ser.flush()
            deadline = time.time() + 1.0
            while time.time() < deadline:
                self.ser.timeout = max(0.1, deadline - time.time())
                line = self.ser.readline()
                if line:
                    text = line.decode("utf-8", errors="replace").strip()
                    print(f"    [{attempt}] RX: {text}")
                    try:
                        msg = json.loads(text)
                        if msg.get("type") == "pong" and msg.get("device") == "vibekeyboard":
                            return True
                    except (json.JSONDecodeError, UnicodeDecodeError):
                        continue
        return False

    @staticmethod
    def _find_candidates():
        """Return Espressif USB ports, CDC-preferred order."""
        candidates = []
        for port in serial.tools.list_ports.comports():
            if port.vid == ESPRESSIF_VID:
                candidates.append(port)

        if not candidates:
            print("No Espressif USB device found. All ports:")
            for port in serial.tools.list_ports.comports():
                desc = f"  {port.device}: {port.description}"
                if port.vid:
                    desc += f" (VID={port.vid:#06x})"
                print(desc)
            sys.exit(1)

        # CDC ACM (usbmodem) first, then UART (usbserial)
        cdc = [p for p in candidates if "usbmodem" in p.device.lower()]
        uart = [p for p in candidates if p not in cdc]
        return cdc + uart


# ─── Event Processor ──────────────────────────────────────────


class EventProcessor:
    """Extract device commands from remote-control-server WS events.
    One instance per session.
    """

    TOOL_COLORS = {
        "Read": "4EC9B0",
        "Edit": "4EC9B0",
        "Write": "4EC9B0",
        "Bash": "DCDCAA",
        "Grep": "4EC9B0",
        "Glob": "4EC9B0",
        "Agent": "BB86FC",
    }
    DEFAULT_COLOR = "4EC9B0"

    MODE_MAP = {
        "plan": "plan",
        "bypassPermissions": "bypass",
        "acceptEdits": "accept",
        "default": "none",
        "dontAsk": "none",
    }

    def __init__(self, bridge: BridgeServer, session_id: str, short_sid: str,
                 server_url: str):
        self.bridge = bridge
        self.session_id = session_id
        self.short_sid = short_sid
        self.server_url = server_url
        self.session_name = None
        self.pending_ask = None
        self.pending_perm = None

    def process_event(self, event: dict):
        etype = event.get("type")
        if etype == "system":
            self._handle_system(event)
        elif etype == "assistant":
            self._handle_assistant(event)
        elif etype == "result":
            self._handle_result(event)
        elif etype == "user":
            self._handle_user(event)
        elif etype == "control_request":
            self._handle_control_request(event)
        elif etype == "control_response":
            self._handle_control_response(event)

    def _handle_system(self, event):
        subtype = event.get("subtype")
        if subtype == "init":
            mode = event.get("permissionMode")
            if mode:
                device_mode = self.MODE_MAP.get(mode, "none")
                self.bridge.send_mode(self.short_sid, device_mode)
                print(f"  [{self.short_sid}] Mode: {mode} -> {device_mode}")
            cwd = event.get("cwd", "")
            if cwd:
                self.session_name = cwd.rsplit("/", 1)[-1]
                print(f"  [{self.short_sid}] Session: {self.session_name}")
        elif subtype == "status":
            mode = event.get("permissionMode")
            if mode:
                device_mode = self.MODE_MAP.get(mode, "none")
                self.bridge.send_mode(self.short_sid, device_mode)
                print(f"  [{self.short_sid}] Mode changed: {mode} -> {device_mode}")

    def _handle_user(self, event):
        message = event.get("message", {})
        content = message.get("content", "")
        if isinstance(content, str):
            text = content.strip()
        elif isinstance(content, list):
            text = " ".join(
                block.get("text", "") for block in content
                if isinstance(block, dict) and block.get("type") == "text"
            ).strip()
        else:
            return
        if text:
            rendered = self._render_markdown(text)
            if rendered:
                self.bridge.send_message(self.short_sid,
                                         "User: " + rendered, "D77757", bg="1A1210")
                print(f"  [{self.short_sid}] User: {rendered[:60]}...")

    def _handle_assistant(self, event):
        message = event.get("message", {})
        content = message.get("content", [])
        for block in content:
            if block.get("type") == "text":
                text = block.get("text", "").strip()
                if text:
                    rendered = self._render_markdown(text)
                    if not rendered:
                        continue
                    MAX_DISPLAY_CHARS = 300
                    truncated = rendered[:MAX_DISPLAY_CHARS]
                    if len(rendered) > MAX_DISPLAY_CHARS:
                        truncated += "..."
                    self.bridge.send_message(self.short_sid, truncated, "FFFFFF")
                    print(f"  [{self.short_sid}] Text: {truncated[:80]}...")
            elif block.get("type") == "tool_use":
                name = block.get("name", "?")
                if name in ("AskUserQuestion",):
                    continue
                inp = block.get("input", {})
                args = self._summarize_tool_input(name, inp)
                color = self.TOOL_COLORS.get(name, self.DEFAULT_COLOR)
                self.bridge.send_tool_activity(
                    self.short_sid, color, name, args, []
                )
                print(f"  [{self.short_sid}] Tool: {name}({args[:60]})")

    def _handle_control_request(self, event):
        req = event.get("request", {})
        if req.get("subtype") != "can_use_tool":
            return
        rid = event.get("request_id") or req.get("request_id")
        if not rid:
            return

        tool_name = req.get("tool_name", "")

        # AskUserQuestion: existing multi-question flow
        if tool_name == "AskUserQuestion":
            inp = req.get("input", {})
            raw_questions = inp.get("questions", [])
            if not raw_questions:
                return

            device_questions = []
            for q in raw_questions:
                q_text = q.get("question", "")
                opts = [o.get("label", o.get("value", "")) for o in q.get("options", [])]
                descs = [o.get("description", "") for o in q.get("options", [])]
                multi = q.get("multiSelect", False)
                if opts:
                    msg = {"q": q_text, "opts": opts, "multi": multi}
                    if any(descs):
                        msg["descs"] = descs
                    device_questions.append(msg)

            if not device_questions:
                return

            self.pending_ask = {
                "rid": rid,
                "questions": raw_questions,
            }

            self.bridge.send_ask_multi(self.short_sid, rid, device_questions)
            print(f"  [{self.short_sid}] Ask -> device: {len(device_questions)} questions")
            return

        # Other tools: forward permission request to device
        inp = req.get("input", {})
        tool_summary = self._summarize_tool_input(tool_name, inp)
        self.pending_perm = {
            "rid": rid,
            "tool_name": tool_name,
        }
        self.bridge.send_permission(self.short_sid, rid, tool_name, tool_summary)
        print(f"  [{self.short_sid}] Perm -> device: {tool_name}({tool_summary[:60]})")

    def _handle_control_response(self, event):
        resp = event.get("response", {})
        mode = resp.get("response", {}).get("mode")
        if mode:
            device_mode = self.MODE_MAP.get(mode, "none")
            self.bridge.send_mode(self.short_sid, device_mode)
            print(f"  [{self.short_sid}] Mode changed (control): {mode} -> {device_mode}")

    def _handle_result(self, event):
        subtype = event.get("subtype", "")
        if subtype == "success":
            cost = event.get("total_cost_usd", 0)
            turns = event.get("num_turns", 0)
            dur = event.get("duration_ms", 0)
            summary = f"${cost:.4f} | {turns} turns | {dur / 1000:.1f}s"
            self.bridge.send_tool_activity(
                self.short_sid, "4EC9B0", "Result", summary, []
            )
            print(f"  [{self.short_sid}] Result: {summary}")

    @staticmethod
    def _render_markdown(text: str) -> str:
        """Convert markdown to plain text suitable for small screen display."""
        import re
        text = re.sub(r'```[\s\S]*?```', '[Code]', text)
        text = re.sub(r'(\n?\|[^\n]+\|[ \t]*\n){2,}', '\n[Table]\n', text)
        text = re.sub(r'!\[([^\]]*)\]\([^)]+\)', '[Image]', text)
        text = re.sub(r'\[([^\]]+)\]\([^)]+\)', r'\1', text)
        text = re.sub(r'^#{1,6}\s+', '', text, flags=re.MULTILINE)
        text = re.sub(r'\*{1,3}(.+?)\*{1,3}', r'\1', text)
        text = re.sub(r'_{1,3}(.+?)_{1,3}', r'\1', text)
        text = re.sub(r'`([^`]+)`', r'\1', text)
        text = re.sub(r'^>\s?', '', text, flags=re.MULTILINE)
        text = re.sub(r'^[-*_]{3,}\s*$', '', text, flags=re.MULTILINE)
        text = re.sub(r'^[\s]*[-*+]\s+', '', text, flags=re.MULTILINE)
        text = re.sub(r'^[\s]*\d+\.\s+', '', text, flags=re.MULTILINE)
        text = re.sub(r'\n{3,}', '\n', text)
        return text.strip()

    @staticmethod
    def _summarize_tool_input(name, inp):
        if name in ("Read", "Write", "Edit"):
            return inp.get("file_path", "")
        elif name == "Bash":
            return inp.get("command", "")[:80]
        elif name == "Grep":
            return f'"{inp.get("pattern", "")}" {inp.get("path", "")}'
        elif name == "Glob":
            return inp.get("pattern", "")
        elif name == "Agent":
            return inp.get("prompt", "")[:60]
        else:
            for v in inp.values():
                if isinstance(v, str):
                    return v[:80]
            return ""


# ─── Multi-Session Manager ────────────────────────────────────


class MultiSessionManager:
    """Manages concurrent WebSocket connections for multiple sessions."""

    def __init__(self, bridge: BridgeServer, server_url: str):
        self.bridge = bridge
        self.server_url = server_url
        self.processors = {}    # short_sid -> EventProcessor
        self.ws_tasks = {}      # short_sid -> asyncio.Task
        self._session_map = {}  # short_sid -> full session_id

    async def run(self):
        """Main loop: discover sessions, manage WS connections, read serial."""
        await self._discover_and_connect()

        reader_task = asyncio.create_task(self._serial_reader())
        discovery_task = asyncio.create_task(self._discovery_loop())

        try:
            # Also wait on all WS tasks
            all_tasks = [reader_task, discovery_task] + list(self.ws_tasks.values())
            await asyncio.gather(*all_tasks, return_exceptions=True)
        except KeyboardInterrupt:
            pass
        finally:
            reader_task.cancel()
            discovery_task.cancel()
            for task in self.ws_tasks.values():
                task.cancel()

    async def _discover_and_connect(self):
        """GET /api/sessions -> find active sessions -> connect to all."""
        import requests

        print(f"Discovering sessions from {self.server_url}...")
        try:
            resp = requests.get(f"{self.server_url}/api/sessions", timeout=5)
            resp.raise_for_status()
        except Exception as e:
            print(f"Failed to reach server: {e}")
            return

        sessions = resp.json()
        active = [s for s in sessions if s.get("status") == "active"]
        if not active:
            print("No active sessions found.")
            return

        print(f"Found {len(active)} active session(s)")

        for s in active:
            sid = s["id"]
            short_sid = sid[:8]
            title = s.get("title", "Untitled")
            self._add_session(sid, short_sid, title)

        # Send session list to device
        self._send_session_list()

        # Fetch initial state for each session
        for short_sid, proc in self.processors.items():
            full_sid = self._session_map[short_sid]
            try:
                detail = requests.get(
                    f"{self.server_url}/api/sessions/{full_sid}", timeout=5
                ).json()
                perm_mode = detail.get("permission_mode")
                if perm_mode:
                    device_mode = EventProcessor.MODE_MAP.get(perm_mode, "none")
                    self.bridge.send_mode(short_sid, device_mode)
                    print(f"  [{short_sid}] Mode: {perm_mode} -> {device_mode}")
            except Exception as e:
                print(f"  [{short_sid}] Failed to fetch detail: {e}")

    def _add_session(self, full_sid, short_sid, title):
        """Add a new session and start its WS connection."""
        if short_sid in self.processors:
            return  # Already connected

        proc = EventProcessor(
            self.bridge, full_sid, short_sid, self.server_url
        )
        proc.session_name = title
        self.processors[short_sid] = proc
        self._session_map[short_sid] = full_sid

        task = asyncio.create_task(
            self._session_ws_loop(proc, full_sid)
        )
        self.ws_tasks[short_sid] = task
        print(f"  [{short_sid}] Connected: {title}")

    def _remove_session(self, short_sid):
        """Remove a session and cancel its WS task."""
        if short_sid in self.ws_tasks:
            self.ws_tasks[short_sid].cancel()
            del self.ws_tasks[short_sid]
        self.processors.pop(short_sid, None)
        self._session_map.pop(short_sid, None)

    def _send_session_list(self):
        """Send current session list to device."""
        session_list = []
        for short_sid, proc in self.processors.items():
            session_list.append({
                "sid": short_sid,
                "name": proc.session_name or short_sid,
            })
        self.bridge.send_sessions(session_list)

    async def _session_ws_loop(self, processor, session_id):
        """WS connection loop for a single session. Auto-reconnects."""
        import websockets

        ws_url = f"{self.server_url.replace('http', 'ws')}/api/ws/{session_id}"
        retry_delay = 1

        while True:
            try:
                async with websockets.connect(ws_url) as ws:
                    print(f"  [{processor.short_sid}] WS connected")
                    retry_delay = 1

                    async for raw in ws:
                        try:
                            msg = json.loads(raw)
                        except json.JSONDecodeError:
                            continue

                        msg_type = msg.get("type")

                        if msg_type == "connection_status":
                            print(f"  [{processor.short_sid}] CLI connected: "
                                  f"{msg.get('cli_connected')}")
                            continue

                        if msg_type == "history":
                            for ev in msg.get("events", []):
                                if ev.get("type") == "system" and ev.get("subtype") == "init":
                                    processor.process_event(ev)
                            continue

                        if "events" in msg:
                            for ev in msg["events"]:
                                processor.process_event(ev)

            except asyncio.CancelledError:
                return
            except (ConnectionRefusedError, OSError) as e:
                print(f"  [{processor.short_sid}] WS failed: {e}. "
                      f"Retry in {retry_delay}s...")
                await asyncio.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
            except Exception as e:
                print(f"  [{processor.short_sid}] WS disconnected: {e}. "
                      f"Retry in {retry_delay}s...")
                await asyncio.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)

    async def _serial_reader(self):
        """Read JSON lines from device serial, route by sid."""
        import requests as req_lib

        loop = asyncio.get_event_loop()
        while True:
            try:
                line = await loop.run_in_executor(None, self.bridge.ser.readline)
            except Exception as e:
                print(f"  Serial read error: {e}")
                await asyncio.sleep(1)
                continue

            if not line:
                continue

            try:
                msg = json.loads(line.decode("utf-8", errors="replace").strip())
            except (json.JSONDecodeError, UnicodeDecodeError):
                continue

            msg_type = msg.get("type")

            if msg_type == "ask_answer":
                await self._handle_ask_answer(msg, req_lib, loop)
            elif msg_type == "perm_answer":
                await self._handle_perm_answer(msg, req_lib, loop)
            elif msg_type == "mode_change":
                await self._handle_mode_change(msg, req_lib, loop)
            elif msg_type == "session_switch":
                sid = msg.get("sid", "")
                print(f"  Device switched to session {sid}")
            else:
                print(f"  Device: {msg}")

    async def _handle_ask_answer(self, msg, req_lib, loop):
        """Process multi-question ask answer from device."""
        sid = msg.get("sid", "")
        proc = self.processors.get(sid)
        if not proc or not proc.pending_ask:
            print(f"  Ask answer for unknown/no-pending session: {sid}")
            return

        ask = proc.pending_ask
        proc.pending_ask = None

        # Build answers dict from per-question selections
        answers = {}
        device_answers = msg.get("answers", [])
        for i, q in enumerate(ask["questions"]):
            q_text = q.get("question", "")
            opts = [o.get("label", o.get("value", "")) for o in q.get("options", [])]
            if i < len(device_answers):
                sel_indices = device_answers[i].get("sel", [])
                selected_labels = [opts[j] for j in sel_indices if 0 <= j < len(opts)]
                answers[q_text] = ", ".join(selected_labels) if selected_labels else ""
            else:
                answers[q_text] = ""

        payload = {
            "request_id": ask["rid"],
            "approved": True,
            "behavior": "allow",
            "updatedInput": {
                "questions": ask["questions"],
                "answers": answers,
            },
        }

        full_sid = self._session_map.get(sid, proc.session_id)
        url = f"{self.server_url}/api/sessions/{full_sid}/permission"
        try:
            resp = await loop.run_in_executor(
                None,
                lambda: req_lib.post(url, json=payload, timeout=10),
            )
            print(f"  [{sid}] Ask answer posted: {resp.status_code} -> {answers}")
        except Exception as e:
            print(f"  [{sid}] Ask answer POST failed: {e}")

    DEVICE_TO_REMOTE_MODE = {
        "plan": "plan",
        "bypass": "bypassPermissions",
        "accept": "acceptEdits",
        "default": "default",
    }

    async def _handle_mode_change(self, msg, req_lib, loop):
        """Process mode change from device Key0 press."""
        sid = msg.get("sid", "")
        device_mode = msg.get("mode", "default")
        remote_mode = self.DEVICE_TO_REMOTE_MODE.get(device_mode, "default")

        full_sid = self._session_map.get(sid)
        if not full_sid:
            print(f"  Mode change for unknown session: {sid}")
            return

        url = f"{self.server_url}/api/sessions/{full_sid}/control"
        payload = {
            "subtype": "set_permission_mode",
            "mode": remote_mode,
        }

        try:
            resp = await loop.run_in_executor(
                None,
                lambda: req_lib.post(url, json=payload, timeout=10),
            )
            print(f"  [{sid}] Mode change posted: {resp.status_code} -> "
                  f"{device_mode} ({remote_mode})")
        except Exception as e:
            print(f"  [{sid}] Mode change POST failed: {e}")

    async def _handle_perm_answer(self, msg, req_lib, loop):
        """Process permission answer from device."""
        sid = msg.get("sid", "")
        proc = self.processors.get(sid)
        if not proc or not proc.pending_perm:
            print(f"  Perm answer for unknown/no-pending session: {sid}")
            return

        perm = proc.pending_perm
        proc.pending_perm = None

        approved = msg.get("approved", False)
        payload = {
            "request_id": perm["rid"],
            "approved": approved,
            "behavior": "allow" if approved else "deny",
        }

        full_sid = self._session_map.get(sid, proc.session_id)
        url = f"{self.server_url}/api/sessions/{full_sid}/permission"
        try:
            resp = await loop.run_in_executor(
                None,
                lambda: req_lib.post(url, json=payload, timeout=10),
            )
            result = "Allowed" if approved else "Denied"
            print(f"  [{sid}] Perm answer posted: {resp.status_code} -> "
                  f"{perm['tool_name']} {result}")
        except Exception as e:
            print(f"  [{sid}] Perm answer POST failed: {e}")

    async def _discovery_loop(self):
        """Periodically poll for new/removed sessions."""
        import requests as req_lib

        loop = asyncio.get_event_loop()
        while True:
            await asyncio.sleep(SESSION_POLL_INTERVAL)
            try:
                resp = await loop.run_in_executor(
                    None,
                    lambda: req_lib.get(
                        f"{self.server_url}/api/sessions", timeout=5
                    ),
                )
                sessions = resp.json()
                active = [s for s in sessions if s.get("status") == "active"]

                active_short_sids = set()
                for s in active:
                    sid = s["id"]
                    short_sid = sid[:8]
                    active_short_sids.add(short_sid)
                    title = s.get("title", "Untitled")
                    if short_sid not in self.processors:
                        print(f"  New session discovered: {title} ({short_sid})")
                        self._add_session(sid, short_sid, title)

                # Check for removed sessions
                current = set(self.processors.keys())
                removed = current - active_short_sids
                for sid in removed:
                    name = self.processors[sid].session_name or sid
                    print(f"  Session removed: {name} ({sid})")
                    self._remove_session(sid)

                if removed or (active_short_sids - current):
                    self._send_session_list()

            except asyncio.CancelledError:
                return
            except Exception as e:
                print(f"  Session discovery error: {e}")


# ─── Single-session WebSocket Bridge (legacy/--session mode) ──


async def run_ws_bridge(bridge, server_url, session_id):
    """Connect to a single session WS. Used with --session flag."""
    import websockets

    short_sid = session_id[:8]
    processor = EventProcessor(bridge, session_id, short_sid, server_url)
    ws_url = f"{server_url.replace('http', 'ws')}/api/ws/{session_id}"
    retry_delay = 1

    # Send session list with single session
    bridge.send_sessions([{"sid": short_sid, "name": "Session"}])

    mgr = MultiSessionManager.__new__(MultiSessionManager)
    mgr.bridge = bridge
    mgr.server_url = server_url
    mgr.processors = {short_sid: processor}
    mgr._session_map = {short_sid: session_id}

    serial_task = asyncio.create_task(mgr._serial_reader())

    try:
        while True:
            try:
                async with websockets.connect(ws_url) as ws:
                    print(f"  WS connected: {ws_url}")
                    retry_delay = 1

                    async for raw in ws:
                        try:
                            msg = json.loads(raw)
                        except json.JSONDecodeError:
                            continue

                        msg_type = msg.get("type")

                        if msg_type == "connection_status":
                            print(f"  CLI connected: {msg.get('cli_connected')}")
                            continue

                        if msg_type == "history":
                            for ev in msg.get("events", []):
                                if ev.get("type") == "system" and ev.get("subtype") == "init":
                                    processor.process_event(ev)
                            continue

                        if "events" in msg:
                            for ev in msg["events"]:
                                processor.process_event(ev)

            except (ConnectionRefusedError, OSError) as e:
                print(f"  WS connection failed: {e}. Retrying in {retry_delay}s...")
                await asyncio.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
            except KeyboardInterrupt:
                break
            except Exception as e:
                print(f"  WS disconnected: {e}. Reconnecting in {retry_delay}s...")
                await asyncio.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
    finally:
        serial_task.cancel()
        try:
            await serial_task
        except asyncio.CancelledError:
            pass


# ─── Demo CLI ─────────────────────────────────────────────────


def demo_cli(bridge):
    """Interactive demo: send test tool activities."""
    print("\nVibeKeyboard Bridge — Interactive Demo")
    print("Commands:")
    print("  t  — send a test tool activity")
    print("  s  — set session name")
    print("  l  — set LED color")
    print("  m  — set Claude Code mode")
    print("  q  — quit\n")

    # Send a demo session list
    bridge.send_sessions([
        {"sid": "demo0001", "name": "demo-project"},
        {"sid": "demo0002", "name": "other-project"},
    ])

    demo_tools = [
        ("Read", "main/ui.c", "4EC9B0", ["Read 287 lines"]),
        ("Edit", "main/ui.c", "4EC9B0", ["+12 -3 lines"]),
        ("Bash", "idf.py build", "4EC9B0", ["Build passed"]),
        ("Grep", '"LV_FLEX", main/*.c', "4EC9B0", ["Found 8 matches"]),
        ("Bash", "npm test", "F44747", ["2 tests failed"]),
    ]
    tool_idx = 0
    active_sid = "demo0001"

    while True:
        try:
            cmd = input("> ").strip().lower()
        except (EOFError, KeyboardInterrupt):
            print()
            break

        if cmd == "q":
            break
        elif cmd == "t":
            name, args, color, results = demo_tools[tool_idx % len(demo_tools)]
            bridge.send_tool_activity(active_sid, color, name, args, results)
            print(f"  Sent: {name}({args}) to {active_sid}")
            tool_idx += 1
        elif cmd == "s":
            try:
                name = input("  session name: ").strip()
            except (EOFError, KeyboardInterrupt):
                print()
                continue
            if name:
                bridge.send_message(active_sid, f"Session: {name}", "4EC9B0")
                print(f"  Session set to: {name}")
        elif cmd == "l":
            try:
                lid = int(input("  LED id (0-7): "))
                r = int(input("  R (0-255): "))
                g = int(input("  G (0-255): "))
                b = int(input("  B (0-255): "))
            except (ValueError, EOFError, KeyboardInterrupt):
                print("  Invalid input")
                continue
            bridge.send_led(lid, r, g, b)
            print(f"  LED {lid} set to ({r},{g},{b})")
        elif cmd == "m":
            try:
                mode = input("  mode (plan/bypass/accept/none): ").strip().lower()
            except (EOFError, KeyboardInterrupt):
                print()
                continue
            if mode in ("plan", "bypass", "accept", "none"):
                bridge.send_mode(active_sid, mode)
                print(f"  Mode set to: {mode}")
            else:
                print("  Invalid mode. Use plan/bypass/accept/none")
        else:
            print("  Unknown command. Use t/s/l/m/q")


# ─── Main ─────────────────────────────────────────────────────


def main():
    parser = argparse.ArgumentParser(description="VibeKeyboard Bridge Server")
    parser.add_argument("--port", "-p", help="Serial port (auto-detect if omitted)")
    parser.add_argument("--baud", "-b", type=int, default=115200, help="Baud rate")
    parser.add_argument("--server", "-s", default="http://localhost:3000",
                        help="Remote control server URL")
    parser.add_argument("--session", help="Session ID (single-session mode)")
    parser.add_argument("--demo", action="store_true", help="Run interactive demo CLI")
    args = parser.parse_args()

    bridge = BridgeServer(port=args.port, baudrate=args.baud)
    bridge.connect()

    try:
        if args.demo:
            demo_cli(bridge)
        elif args.session:
            asyncio.run(run_ws_bridge(bridge, args.server, args.session))
        else:
            # Multi-session auto-discovery mode
            mgr = MultiSessionManager(bridge, args.server)
            asyncio.run(mgr.run())
    finally:
        bridge.disconnect()


if __name__ == "__main__":
    main()
