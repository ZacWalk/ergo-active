#!/usr/bin/env python3
"""End-to-end headless MCP session test for ergo-active: exercises activity_summary, activity_history against
a synthetic -data: folder, and break_interval_set."""

import os
import sys
import tempfile

sys.dont_write_bytecode = True


def main():
    if len(sys.argv) < 3:
        print("usage: test_mcp_session.py <libdesktop_tools_dir> <ergo_active_exe>", file=sys.stderr)
        return 2

    tools_dir, exe = sys.argv[1], sys.argv[2]
    sys.path.insert(0, tools_dir)
    from mcp_client import McpError, Session, ToolError  # noqa: E402

    failures = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as data_dir:
        with open(os.path.join(data_dir, "history.csv"), "w", encoding="utf-8") as f:
            f.write("date,active_minutes,break_count,longest_stretch,score,keyboard_ticks,mouse_ticks,idle_ticks,locked_ticks,micro_pauses\n")
            f.write("2026-12-01,180,6,35,92,600,480,200,100,12\n")
            f.write("2026-12-02,240,8,40,95,800,640,220,120,15\n")

        try:
            with Session(exe, args=[f"-data:{data_dir}"], allow="write,capture", timeout=60) as session:
                info = session.server.get("serverInfo", {})
                check(info.get("name") == "ergo-active", f"serverInfo names ergo-active ({info.get('name')})")
                check("activity_summary" in session.server.get("instructions", ""),
                      "instructions describe ergo-active tools")

                tools = set(session.tools())
                expected = {"activity_summary", "activity_history", "break_interval_set"}
                check(expected.issubset(tools), f"ergo-active tools offered ({sorted(expected & tools)})")

                snapshot = session.call("snapshot", {"view": "dashboard"}, check=True)["structuredContent"]
                nodes = snapshot["nodes"]
                exit_buttons = [node for node in nodes if node["role"] == "button" and node["name"] == "Exit"]
                check(len(exit_buttons) == 1, "the dashboard exposes one Exit button")
                check(not any(node["role"] == "menu_bar" or node["name"] == "Hide to tray" for node in nodes),
                      "the dashboard has no app menu or tray button without a tray")
                if exit_buttons:
                    exit_press = session.call("press", {"view": "dashboard", "id": exit_buttons[0]["id"]})
                    check(exit_press.get("isError") is True, "the agent cannot press the Exit button")

                for width, wide in ((700, False), (1800, True)):
                    session.call("resize_window", {"width": width, "height": 640}, check=True)
                    nodes = session.call("snapshot", {"view": "dashboard"}, check=True)["structuredContent"]["nodes"]
                    names = {node["name"] for node in nodes}
                    check(("ergo-active" in names) == wide, f"title follows the dashboard width ({width})")
                    if wide:
                        check(any("micro-pause" in name for name in names), "micro-pauses fit beside the slider")
                    check({"Break interval (minutes)", "Break interval", "Exit"} <= names
                          and any(node["id"] == 2 for node in nodes),
                          f"notice, interval and Exit remain available ({width})")

                summary = session.call("activity_summary", {"bucket_minutes": 30}, check=True)["structuredContent"]
                check(len(summary.get("timeline", [])) == 8 and "score" in summary and "urgency" in summary,
                      f"activity_summary returns today's stats and 8x30m timeline ({len(summary.get('timeline', []))} buckets)")

                hist = session.call("activity_history", {"days": 10}, check=True)["structuredContent"]
                dates = [r["date"] for r in hist.get("records", [])]
                check("2026-12-01" in dates and "2026-12-02" in dates and hist.get("days", 0) >= 2,
                      f"activity_history reads synthetic history.csv ({dates})")

                updated = session.call("break_interval_set", {"minutes": 45}, check=True)["structuredContent"]
                check(updated.get("break_interval_minutes") == 45,
                      f"break_interval_set updates interval to 45 ({updated.get('break_interval_minutes')})")

                code = session.close()
                check(code == 0, f"session closes cleanly (exit code {code})")
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"ergo-active MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
