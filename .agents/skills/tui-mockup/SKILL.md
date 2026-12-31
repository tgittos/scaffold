---
name: tui-mockup
description: Mock up a proposed change to scaffold's terminal UI: recolour a real screenshot for theme/palette ideas (retheme.py), or draw layout/component sketches with the local image model (draw-things-cli). Use when the user asks "show me what it would look like if...", wants to see a UX/UI idea for scaffold before implementing it, or wants to compare theme, layout or component directions for the TUI. Does not modify or build scaffold code.
---

# tui-mockup

Turn a proposed UX change for scaffold's TUI into one or more generated mockup
images, rendered locally by `draw-things-cli` (FLUX.2 klein 4B, 6-bit).

The image is a design sketch: it shows layout, hierarchy, grouping, density and
colour so the direction can be judged before code is written. It is not a
specification — the 4B model cannot spell reliably and alignment is approximate.

## Pick the method first

- **Theme / palette proposal** (colours, contrast, "what if scaffold was
  cyberpunk?") — do **not** use the image model; it will not recolour a seed
  and cannot spell from scratch. Recolour the real baseline screenshot with
  `scripts/retheme.py` (palette mapping, real text, exact layout):
  `retheme.py references/screens/idle.png OUT.png --preset cyberpunk`, or
  `--set accent=#ff2bd6 --set text=#c9f7ff` for other colours. It needs a
  python3 with Pillow (`python3`, not scaffold's embedded interpreter).
- **Layout / component / structure proposal** ("a border around the input",
  "move the agents line") — `scripts/mockup.sh` seeded from a baseline
  screenshot (img2img); it keeps the real screen and applies the change.
- **Loose idea, no need to match the current screen** — text-to-image with
  `scripts/mockup.sh`; judge shape and mood only.

## Workflow

1. **Read the change.** If the proposal touches real code (the prompt, footer,
   transcript, a component), read that code and `references/look.md` so the
   mockup matches how scaffold actually draws. If it is a purely new idea, use
   the closest screen in `references/screens/` as the baseline.
2. **Pick a baseline.**
   - *Current screen plus one change* — img2img seeded from a real screenshot in
     `references/screens/` (or a screenshot the user provides):
     `mockup.sh OUT.png "prompt" --image references/screens/idle.png --strength 0.55`.
     Start around 0.45–0.6; lower preserves more of the original screen, higher
     lets the layout change more. This is the default choice: it keeps scaffold's
     real layout, palette and copy.
   - *New look, loose sketch* — text-to-image (`mockup.sh OUT.png "prompt"`).
     Only for ideas that don't need to match the current screen. Expect the
     model to invent gibberish copy and drift on colours; judge the shape only.
3. **Write the prompt** using the recipe below. Describe the *visual change*
   and the resulting screen, not the motivation.
4. **Generate 2 seeds** (or 2–3 prompt variants) in parallel.
5. **Look at every image** and critique it against the proposal: is the change
   present? did it keep the scaffold look? is the layout plausible? Iterate on
   the prompt once or twice, fixing what failed.
6. **Present** the best image(s) with the file path, the seed (so it can be
   regenerated), and a short note on what the image does and does not convey.

Never edit scaffold source to produce a mockup. The output images are the
deliverable.

## Prompt recipe

Keep it to 2–4 sentences: overall frame, then top-to-bottom layout, then the
proposed change, then constraints.

- **Frame:** "Flat screenshot of a terminal user interface: pure black
  background, light grey monospace text, classic ANSI colours." (The script
  prepends this unless `--raw`.)
- **Layout:** describe regions top to bottom, e.g. "At the top a user message
  band with a slightly lighter dark-grey background. Below it grey assistant
  text and three tool lines, each starting with a green checkmark. At the
  bottom a status line: small dim grey text on the left, a context percentage
  and model name right-aligned on the far right."
- **The change:** state it as a visual fact, not a wish: "The input row at the
  bottom — a cyan `>` prompt followed by a grey placeholder — sits inside a thin
  rounded rectangle border in dark grey, with one column of padding on each
  side." Avoid "instead of", "should", "maybe".
- **Constraints:** "No window chrome, no title bar, no desktop. Keep the rest of
  the screen unchanged." (The negative prompt covers chrome unless `--raw`.)
- **Copy:** keep every piece of text to a few words. Do not put real sentences,
  long code, or exact token counts in the prompt — the model will turn them
  into gibberish. Use short representative labels (`> fix the export bug`,
  `✓ read_file`, `17.6%/1.0M`).

Useful steering words: *thin rounded border* / *heavy double border* / *box
drawn with box-drawing characters*; *dim grey* / *cyan accent* / *inverse
highlight*; *aligned to the right edge*; *one blank row of spacing*.

## Script

`scripts/mockup.sh OUT.png "prompt" [--image FILE] [--strength 0.55] [--seed N] [--ratio 16:10|16:9|4:3|1:1] [--raw] [--steps N]`

- Prepends the scaffold style preamble and negative prompt unless `--raw`.
- Prints `OUT.png (seed N)`; reuse `--seed` to reproduce or to explore nearby.
- Model: `flux_2_klein_4b_q6p.ckpt` (override with `MOCKUP_MODEL`).
- Write outputs somewhere disposable like `/tmp/scaffold-mockups/`.

`scripts/retheme.py IN.png OUT.png [--preset cyberpunk] [--set ROLE=#rrggbb ...]`

- Roles: `bg band dim text white accent green magenta yellow red` (defaults are
  scaffold's real colours; see `--help`).
- Presets: `cyberpunk` (deep purple-black, hot pink prompt, electric cyan,
  neon lime). Combine `--preset` with `--set` to adjust one role.

## Files

- `references/look.md` — scaffold's palette, glyphs, components and screen
  contents, distilled from `lib/ui/tui`.
- `references/screens/idle.png`, `references/screens/busy.png` — baseline
  screenshots for img2img seeding.
