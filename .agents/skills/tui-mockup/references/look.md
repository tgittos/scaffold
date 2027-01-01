# How scaffold's TUI looks

Distilled from `lib/ui/tui` (theme, view and components). Use this to write
mockup prompts that match the real screen.

## Palette

| Token | Look | Used for |
|---|---|---|
| background | black `#000000` | whole screen |
| text | light grey `#bbbbbb` (ANSI default fg) | body text |
| dim | grey text, lower emphasis (ANSI dim) | secondary text, borders, footer |
| accent / prompt / link / spinner | cyan (ANSI 6) | `>` prompt, pointers, links, spinner |
| success | green (ANSI 2) | `✓` tool lines, `success` status |
| warning | yellow (ANSI 3) | warnings, high context usage |
| error | red (ANSI 1) | `✗` failures |
| magenta | magenta (ANSI 5) | numbers in code, highlight |
| heading | bold grey | markdown headings |
| user message | grey text on a dark grey band `#373737` | user's prompt in the transcript |
| selection | inverse video | selected list row / completion |
| code border / table border | dim grey | thin box-drawing borders |
| thinking | dim grey | reasoning text |

A monochrome theme also exists (no colour at all), but the default is the
coloured one above.

## Screen layout

Fullscreen, top to bottom:

1. **Transcript** — fills most of the screen, newest content at the bottom.
   - User message: one or more lines on a `#373737` band spanning the width.
   - Assistant text: markdown, wrapped, blank rows between paragraphs.
   - Thinking: dim grey text, prefixed/indented.
   - Tool calls: one line each, `✓` (green) or `✗` (red) then the tool name and
     a short dim argument summary, e.g. `✓ read_file (src/app.c)`.
   - Code blocks: monospace, language label above or in the border, thin dim
     box-drawing border, basic syntax colouring (keywords bold, strings green,
     numbers magenta, comments dim).
   - Tables: dim borders, header row.
   - One blank row between transcript items.
2. **Agents line** (only while subagents/background tasks run): a dim grey line
   just above the status footer, e.g. `1 agent: review writers (18s)`.
3. **Prompt row** (interactive): a cyan `>` followed by a space and the input
   text or grey placeholder; block cursor. Slash-command completions appear
   directly below it as a list with `❯` in cyan on the highlighted row.
4. **Status footer** (bottom line): left-aligned dim text — `● Working...`
   while busy, otherwise token counts like `412 tokens  185k session`; right-
   aligned dim text — context usage percentage and model name, e.g.
   `17.6%/1.0M  deepseek/deepseek-v4.1-flash-1214`. Context % turns yellow at
   high usage and red at critical.

Spacing: transcript fills the space; the prompt sits just above the footer with
one blank row between prompt and footer when idle (and the agents line takes
that row while busy). Borders around the prompt or a panel are drawn in dim
grey with rounded box-drawing characters (`╭─╮│╰╯`).

## Components (for proposal mockups)

- **TextInput**: cyan `>` prompt, grey placeholder text, block cursor.
- **SelectList / completions**: rows of `  label` with the highlighted row
  prefixed `❯` in cyan (or drawn inverse).
- **Confirm**: a question line with `[y/N]`-style choice, selected option
  highlighted inverse or cyan.
- **ProgressBar**: filled blocks in cyan, empty in dim grey, percentage text.
- **Spinner**: cyan braille/block spinner next to dim status text.
- **ScrollView**: optional dim scrollbar on the right edge.
- **Box / panel**: thin dim rounded border, optional title.

## Sample screen contents

**Idle**

- user band: `> the invoice export drops the last row on page 2 — can you track it down?`
- assistant: `Looking at the export loop in src/invoices/export.c — I suspect the pagination bound is off by one.`
- tool lines: `✓ read_file (src/invoices/export.c)`, `✓ grep (count - 1)`, `✓ grep (export_invoices)`
- assistant: `Found it — export_invoices loops to count - 1, so the last row of every page is dropped.`
- short code block (a `for` loop with a comment)
- assistant: `Changed the bound to i < count and added a regression test for a single-page export.`
- footer left: `412 tokens   185k session`; footer right: `17.6%/1.0M  deepseek/deepseek-v4.1-flash-1214`
- prompt: cyan `>` with cursor

**Busy**

- same transcript, plus a spinner and `● Working...` in the footer left
- agents line above the footer: `1 agent: review writers (18s)`
- footer right unchanged

`references/screens/idle.png` and `references/screens/busy.png` show these
rendered from the real components.
