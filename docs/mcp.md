# ergo-active MCP server

`ergo-active-64 -mcp [-data:<folder>]` serves the ergo-active dashboard over the
Model Context Protocol (MCP) on stdin and stdout so an agent can query today's
ergonomic score, active time, break countdown, 4-hour activity timeline and
30-day history, adjust the break interval for testing/previewing, and capture
dashboard screenshots. The shared protocol, switches, generic window tools,
`-tool:` mode and Python client belong to
[libdesktop's docs/mcp.md](../../libdesktop/docs/mcp.md).

## Configuration

Register `exe\ergo-active-64.exe` (`build/linux-release/ergo-active-64` on Linux,
`build/macos-release/ergo-active-64.app/Contents/MacOS/ergo-active-64` on macOS)
as a stdio MCP server. An agent session takes **no** instance lock,
shows **no** tray icon and writes **nothing** to the user's saved history or
settings, so it runs safely alongside a live break reminder.

**VS Code (`.vscode/mcp.json`):**

```json
{
  "servers": {
    "ergo-active": {
      "type": "stdio",
      "command": "C:\\path\\to\\ergo-active-64.exe",
      "args": ["-mcp", "-mcp-allow:capture"]
    }
  }
}
```

**GitHub Copilot CLI (`%USERPROFILE%\.copilot\mcp-config.json`), Claude Desktop or Cursor:**

```json
{
  "mcpServers": {
    "ergo-active": {
      "type": "stdio",
      "command": "C:\\path\\to\\ergo-active-64.exe",
      "args": ["-mcp", "-mcp-allow:capture"]
    }
  }
}
```

Pass `-data:<folder>` in `args` to read a specific or synthetic `history.csv` /
`usage.dat` directory instead of the user's default data folder.

## Permission tiers

| Tier | Allows in ergo-active |
|------|-----------------------|
| (none) | `status`, `help`, `diagnostics`, `list_windows`, `snapshot`, `wait_until_idle`, `log_read`, `job_wait`, `job_cancel`, `activity_summary`, `activity_history` |
| `write` | `break_interval_set`, `act`, `press`, `set_text`, `run_command`, `keys`, `type_text`, `resize_window`, `window_command` (changes stay in memory for the session) |
| `capture` | `screenshot` |
| Refused | the Exit command, including the dashboard button (left to a user watching `-mcp-ui:visible`; close stdin to end the session) |

## Application tools

| Tool | Tier | Purpose |
|------|------|---------|
| `activity_summary` | `read` | Today's score, active/keyboard/mouse/idle/locked minutes, break urgency, next break countdown and bucketed 4-hour activity timeline (`bucket_minutes`, default 15) |
| `activity_history` | `read` | Up to 30 days of stored daily records (`days`, default 30) plus period averages (`average_score`, `average_active_minutes`, `total_breaks`) |
| `break_interval_set` | `write` | Sets the break reminder interval (`minutes`, 20..120), syncing slider and box in memory |

The application's view, in `snapshot` and the acting tools' answers, reports
`break_interval_minutes`, `activity_known`, optional `notice`,
and `status` (`score`, `active_minutes`, `next_break_minutes`, `breaks`,
`longest_stretch_minutes`, `micro_pauses`).

## Example workflows

**Review ergonomic habits and break streaks:**

- Call `activity_summary` to check today's score, longest continuous stretch and minutes until the next break.
- Call `activity_history` (`days=14`) to summarise the last two weeks' average score, active hours and break frequency.

**Test or screenshot the dashboard against synthetic data:**

```powershell
python ..\libdesktop\tools\mcp_client.py --exe .\exe\ergo-active-64.exe `
  --args=-data:C:\path\to\demo-data --allow write,capture `
  --call break_interval_set minutes=45 --call screenshot path=dashboard.png
```

## Testing

```powershell
.\dd.ps1 test -L ergo-active            # usage, dashboard, agent, mcp, manifest, dd-h and alloc-sites
```

`ergo-active-agent` runs libdesktop's smoke test and `ergo-active-mcp`
([tests/test_mcp_session.py](../tests/test_mcp_session.py)) exercises
`activity_summary`, `activity_history` (against a temporary `-data:` folder) and
`break_interval_set` headlessly. It also checks that resizing keeps the reminder
and interval controls available, and that the no-tray dashboard offers an Exit
button, but agents cannot press it.
