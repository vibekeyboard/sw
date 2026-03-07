#!/usr/bin/env python3
"""VibeKeyboard Bridge Server — USB CDC communication with ESP32-S2 device.

Connects to remote-control-server via WebSocket to receive real-time Claude Code
session events, then forwards filtered tool activity and mode changes to the
keyboard device over USB CDC serial.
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


class BridgeServer:
    def __init__(self, port=None, baudrate=115200):
        self.port = port
        self.baudrate = baudrate
        self.ser = None
        self._write_queue = queue.Queue(maxsize=64)
        self._writer_thread = None

    def connect(self):
        if not self.port:
            self.port = self._find_device()
        self.ser = serial.Serial(self.port, self.baudrate, timeout=1, write_timeout=2)
        self._writer_thread = threading.Thread(target=self._writer_loop, daemon=True)
        self._writer_thread.start()
        print(f"Connected to {self.port}")

    def disconnect(self):
        if self._writer_thread:
            self._write_queue.put(None)
            self._writer_thread.join(timeout=3)
        if self.ser and self.ser.is_open:
            self.ser.close()
            print("Disconnected")

    def send_tool_activity(self, session_id, badge_color, toolname, tool_args, tool_results=None):
        msg = {
            "cmd": "tool",
            "sid": session_id,
            "color": badge_color,
            "name": toolname,
            "args": tool_args,
            "results": tool_results or [],
        }
        self._send_json(msg)

    def send_led(self, led_id, r, g, b):
        msg = {"cmd": "led", "id": led_id, "r": r, "g": g, "b": b}
        self._send_json(msg)

    def send_message(self, text, color="FFFFFF", bg=None):
        msg = {"cmd": "msg", "text": text, "color": color}
        if bg:
            msg["bg"] = bg
        self._send_json(msg)

    def send_session(self, name):
        self._send_json({"cmd": "session", "name": name})

    def send_mode(self, mode):
        """mode: 'plan' / 'bypass' / 'accept' / 'none'"""
        self._send_json({"cmd": "mode", "mode": mode})

    def send_ask(self, rid, question, options, multi_select, q_index=0, q_total=1):
        self._send_json({
            "cmd": "ask",
            "rid": rid,
            "q": question,
            "opts": options,
            "multi": multi_select,
            "qidx": q_index,
            "qtotal": q_total,
        })

    def _send_json(self, obj):
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        try:
            self._write_queue.put_nowait(line.encode("utf-8"))
        except queue.Full:
            print(f"  Write queue full, dropping: {line[:40]}...")

    def _writer_loop(self):
        CHUNK = 64  # match USB CDC endpoint size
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

    @staticmethod
    def _find_device():
        for port in serial.tools.list_ports.comports():
            if port.vid == ESPRESSIF_VID:
                print(f"Found Espressif device: {port.device} ({port.description})")
                return port.device
        print("No Espressif USB device found. Available ports:")
        for port in serial.tools.list_ports.comports():
            print(f"  {port.device}: {port.description} (VID={port.vid:#06x})" if port.vid else f"  {port.device}: {port.description}")
        sys.exit(1)


# ─── Event Processor ──────────────────────────────────────────


class EventProcessor:
    """Extract device commands from remote-control-server WS events."""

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

    def __init__(self, bridge: BridgeServer, session_id=None, server_url=None):
        self.bridge = bridge
        self.session_name = None
        self._session_id = session_id
        self._server_url = server_url
        self.pending_ask = None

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
                self.bridge.send_mode(device_mode)
                print(f"  Mode: {mode} -> {device_mode}")
            cwd = event.get("cwd", "")
            if cwd:
                self.session_name = cwd.rsplit("/", 1)[-1]
                self.bridge.send_session(self.session_name)
                print(f"  Session: {self.session_name}")
        elif subtype == "status":
            mode = event.get("permissionMode")
            if mode:
                device_mode = self.MODE_MAP.get(mode, "none")
                self.bridge.send_mode(device_mode)
                print(f"  Mode changed: {mode} -> {device_mode}")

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
                self.bridge.send_message("User: " + rendered, "D77757", bg="1A1210")
                print(f"  User: {rendered[:]}...")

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
                    self.bridge.send_message(truncated, "FFFFFF")
                    print(f"  Text: {truncated[:80]}...")
            elif block.get("type") == "tool_use":
                name = block.get("name", "?")
                # Skip tools that produce their own interactive UI on the device
                if name in ("AskUserQuestion",):
                    continue
                inp = block.get("input", {})
                args = self._summarize_tool_input(name, inp)
                color = self.TOOL_COLORS.get(name, self.DEFAULT_COLOR)
                self.bridge.send_tool_activity(
                    self.session_name or "", color, name, args, []
                )
                print(f"  Tool: {name}({args[:60]})")

    def _handle_control_request(self, event):
        req = event.get("request", {})
        if req.get("subtype") != "can_use_tool" or req.get("tool_name") != "AskUserQuestion":
            return
        rid = event.get("request_id") or req.get("request_id")
        if not rid:
            return
        inp = req.get("input", {})
        questions = inp.get("questions", [])
        if not questions:
            return

        self.pending_ask = {
            "rid": rid,
            "session_id": self._session_id,
            "questions": questions,
            "q_index": 0,
            "answers": {},
        }
        self._send_current_question()

    def _send_current_question(self):
        ask = self.pending_ask
        idx = ask["q_index"]
        q = ask["questions"][idx]
        q_text = q.get("question", "")
        opts = [o.get("label", o.get("value", "")) for o in q.get("options", [])]
        multi = q.get("multiSelect", False)
        total = len(ask["questions"])
        if not opts:
            return
        self.bridge.send_ask(ask["rid"], q_text, opts, multi, idx, total)
        print(f"  Ask -> device: Q{idx+1}/{total} {q_text[:50]} ({len(opts)} opts)")

    def _handle_control_response(self, event):
        resp = event.get("response", {})
        mode = resp.get("response", {}).get("mode")
        if mode:
            device_mode = self.MODE_MAP.get(mode, "none")
            self.bridge.send_mode(device_mode)
            print(f"  Mode changed (control): {mode} -> {device_mode}")

    def _handle_result(self, event):
        subtype = event.get("subtype", "")
        if subtype == "success":
            cost = event.get("total_cost_usd", 0)
            turns = event.get("num_turns", 0)
            dur = event.get("duration_ms", 0)
            summary = f"${cost:.4f} | {turns} turns | {dur / 1000:.1f}s"
            self.bridge.send_tool_activity(
                self.session_name or "", "4EC9B0", "Result", summary, []
            )
            print(f"  Result: {summary}")

    @staticmethod
    def _render_markdown(text: str) -> str:
        """Convert markdown to plain text suitable for small screen display."""
        import re
        # 1. 代码块 → [Code]
        text = re.sub(r'```[\s\S]*?```', '[Code]', text)
        # 2. 表格（连续含 | 的行）→ [Table]
        text = re.sub(r'(\n?\|[^\n]+\|[ \t]*\n){2,}', '\n[Table]\n', text)
        # 3. 图片
        text = re.sub(r'!\[([^\]]*)\]\([^)]+\)', '[Image]', text)
        # 4. 链接 → 保留文本
        text = re.sub(r'\[([^\]]+)\]\([^)]+\)', r'\1', text)
        # 5. 标题标记
        text = re.sub(r'^#{1,6}\s+', '', text, flags=re.MULTILINE)
        # 6. 粗体/斜体
        text = re.sub(r'\*{1,3}(.+?)\*{1,3}', r'\1', text)
        text = re.sub(r'_{1,3}(.+?)_{1,3}', r'\1', text)
        # 7. 行内代码
        text = re.sub(r'`([^`]+)`', r'\1', text)
        # 8. 引用
        text = re.sub(r'^>\s?', '', text, flags=re.MULTILINE)
        # 9. 水平线
        text = re.sub(r'^[-*_]{3,}\s*$', '', text, flags=re.MULTILINE)
        # 10. 列表前缀
        text = re.sub(r'^[\s]*[-*+]\s+', '', text, flags=re.MULTILINE)
        text = re.sub(r'^[\s]*\d+\.\s+', '', text, flags=re.MULTILINE)
        # 11. 压缩连续空行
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


# ─── WebSocket Bridge ─────────────────────────────────────────


async def _serial_reader(bridge, processor, server_url):
    """Read JSON lines from device serial, handle ask_answer responses."""
    import requests as req_lib

    loop = asyncio.get_event_loop()
    while True:
        try:
            line = await loop.run_in_executor(None, bridge.ser.readline)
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

        if msg.get("type") == "ask_answer" and processor.pending_ask:
            ask = processor.pending_ask
            idx = ask["q_index"]
            q = ask["questions"][idx]
            q_text = q.get("question", "")
            opts = [o.get("label", o.get("value", "")) for o in q.get("options", [])]
            sel_indices = msg.get("sel", [])
            selected_labels = [opts[i] for i in sel_indices if 0 <= i < len(opts)]
            answer_str = ", ".join(selected_labels) if selected_labels else ""
            ask["answers"][q_text] = answer_str

            if idx + 1 < len(ask["questions"]):
                # More questions to go — send next one
                ask["q_index"] = idx + 1
                processor._send_current_question()
            else:
                # All questions answered — POST to remote-control-server
                processor.pending_ask = None
                payload = {
                    "request_id": ask["rid"],
                    "approved": True,
                    "behavior": "allow",
                    "updatedInput": {
                        "questions": ask["questions"],
                        "answers": ask["answers"],
                    },
                }
                sid = ask["session_id"]
                url = f"{server_url}/api/sessions/{sid}/permission"
                try:
                    resp = await loop.run_in_executor(
                        None,
                        lambda: req_lib.post(url, json=payload, timeout=10),
                    )
                    print(f"  Ask answer posted: {resp.status_code} -> {ask['answers']}")
                except Exception as e:
                    print(f"  Ask answer POST failed: {e}")
        else:
            # Forward other device messages (key/rotary events) — just log
            print(f"  Device: {msg}")


async def run_ws_bridge(bridge, server_url, session_id):
    """Connect to remote-control-server WS, forward events to device. Auto-reconnect."""
    import websockets

    processor = EventProcessor(bridge, session_id=session_id, server_url=server_url)
    ws_url = f"{server_url.replace('http', 'ws')}/api/ws/{session_id}"
    retry_delay = 1

    # Start serial reader as a background task
    serial_task = asyncio.create_task(_serial_reader(bridge, processor, server_url))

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

                        # Real-time event batch: {"events": [...]}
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
                # websockets.ConnectionClosed and other unexpected errors
                print(f"  WS disconnected: {e}. Reconnecting in {retry_delay}s...")
                await asyncio.sleep(retry_delay)
                retry_delay = min(retry_delay * 2, 30)
    finally:
        serial_task.cancel()
        try:
            await serial_task
        except asyncio.CancelledError:
            pass


# ─── Auto-discover Session ────────────────────────────────────


def auto_discover_and_connect(bridge, server_url):
    """GET /api/sessions -> find latest active session -> connect."""
    import requests

    print(f"Discovering sessions from {server_url}...")
    try:
        resp = requests.get(f"{server_url}/api/sessions", timeout=5)
        resp.raise_for_status()
    except Exception as e:
        print(f"Failed to reach server: {e}")
        print("Use --session <id> to specify a session manually.")
        return

    sessions = resp.json()
    active = [s for s in sessions if s.get("status") == "active"]
    if not active:
        print("No active sessions found. Use --session <id> to specify.")
        return

    latest = max(active, key=lambda s: s.get("created_at", 0))
    sid = latest["id"]
    title = latest.get("title", "Untitled")
    print(f"Auto-connecting to: {title} ({sid[:8]}...)")
    bridge.send_session(title)

    # Fetch session detail to get permission_mode
    try:
        detail = requests.get(f"{server_url}/api/sessions/{sid}", timeout=5).json()
        perm_mode = detail.get("permission_mode")
        if perm_mode:
            device_mode = EventProcessor.MODE_MAP.get(perm_mode, "none")
            bridge.send_mode(device_mode)
            print(f"  Mode: {perm_mode} -> {device_mode}")
    except Exception as e:
        print(f"  Failed to fetch session detail: {e}")

    asyncio.run(run_ws_bridge(bridge, server_url, sid))


# ─── Demo CLI (preserved) ─────────────────────────────────────


def demo_cli(bridge):
    """Interactive demo: send test tool activities."""
    print("\nVibeKeyboard Bridge — Interactive Demo")
    print("Commands:")
    print("  t  — send a test tool activity")
    print("  s  — set session name")
    print("  l  — set LED color")
    print("  m  — set Claude Code mode")
    print("  q  — quit\n")

    demo_tools = [
        ("Read", "main/ui.c", "4EC9B0", ["Read 287 lines"]),
        ("Edit", "main/ui.c", "4EC9B0", ["+12 -3 lines"]),
        ("Bash", "idf.py build", "4EC9B0", ["Build passed"]),
        ("Grep", '"LV_FLEX", main/*.c', "4EC9B0", ["Found 8 matches"]),
        ("Bash", "npm test", "F44747", ["2 tests failed"]),
    ]
    tool_idx = 0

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
            bridge.send_tool_activity("vibekeyboard — demo", color, name, args, results)
            print(f"  Sent: {name}({args})")
            tool_idx += 1
        elif cmd == "s":
            try:
                name = input("  session name: ").strip()
            except (EOFError, KeyboardInterrupt):
                print()
                continue
            if name:
                bridge.send_tool_activity(name, "4EC9B0", "Session", "update", [f"Switched to {name}"])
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
                bridge.send_mode(mode)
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
    parser.add_argument("--session", help="Session ID to connect to")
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
            auto_discover_and_connect(bridge, args.server)
    finally:
        bridge.disconnect()


if __name__ == "__main__":
    main()
