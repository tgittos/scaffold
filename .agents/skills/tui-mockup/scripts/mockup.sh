#!/bin/sh
# Generate a mockup image of a scaffold TUI proposal with draw-things-cli.
#
# Usage:
#   mockup.sh OUT.png "proposal prompt" [options]
#
# Options:
#   --image FILE       Seed from an image (img2img). Use a real screenshot
#                      (references/screens/*.png) to keep the current layout.
#   --strength F       img2img denoising strength, 0..1 (default 0.55).
#                      Lower keeps more of the seed; higher allows more change.
#   --seed N           Sampling seed (default random, printed so it can be reused).
#   --ratio R          16:10 (default), 16:9, 4:3 or 1:1.
#   --raw              Do not prepend the scaffold style preamble or negative prompt.
#   --steps N          Sampling steps (default: model recommendation).
set -eu

usage() {
  sed -n '4,17p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
}

[ $# -ge 2 ] || usage
out=$1
prompt=$2
shift 2

image=""
strength=0.55
seed=""
ratio=16:10
raw=0
steps=""

while [ $# -gt 0 ]; do
  case $1 in
    --image)    image=$2; shift 2 ;;
    --strength) strength=$2; shift 2 ;;
    --seed)     seed=$2; shift 2 ;;
    --ratio)    ratio=$2; shift 2 ;;
    --raw)      raw=1; shift ;;
    --steps)    steps=$2; shift 2 ;;
    -h|--help)  usage ;;
    *) echo "unknown option: $1" >&2; usage ;;
  esac
done

# draw-things-cli requires each side to be a multiple of 64.
case $ratio in
  16:10) w=1024 h=640 ;;
  16:9)  w=1024 h=576 ;;
  4:3)   w=1024 h=768 ;;
  1:1)   w=768  h=768 ;;
  *) echo "ratio must be 16:10, 16:9, 4:3 or 1:1" >&2; exit 2 ;;
esac

model=${MOCKUP_MODEL:-flux_2_klein_4b_q6p.ckpt}
cli=${DRAW_THINGS_CLI:-$(command -v draw-things-cli || echo /opt/homebrew/bin/draw-things-cli)}
if [ ! -x "$cli" ]; then
  echo "draw-things-cli not found. Install it and the model:" >&2
  echo "  brew install drawthingsai/draw-things/draw-things-cli" >&2
  echo "  draw-things-cli models ensure --model $model" >&2
  exit 1
fi

style='Flat screenshot of a terminal user interface: pure black background, light grey monospace text, classic ANSI colours (cyan accents, green success, yellow warning, red error). No window chrome, no title bar, no desktop, no photograph.'
negative='macOS window chrome, title bar, traffic light buttons, window borders, desktop background, photograph, 3D render, glossy, shadow, watermark'

if [ "$raw" -eq 1 ]; then
  full_prompt=$prompt
  neg=""
else
  full_prompt="$style $prompt"
  neg=$negative
fi

if [ -z "$seed" ]; then
  seed=$(( $(od -An -N2 -tu2 /dev/urandom) % 100000 ))
fi

mkdir -p "$(dirname "$out")"

set -- "$cli" generate --model "$model" --prompt "$full_prompt" \
  --width "$w" --height "$h" --seed "$seed" --disable-preview --output "$out"
[ -n "$neg" ] && set -- "$@" --negative-prompt "$neg"
[ -n "$steps" ] && set -- "$@" --steps "$steps"
if [ -n "$image" ]; then
  [ -f "$image" ] || { echo "seed image not found: $image" >&2; exit 1; }
  set -- "$@" --image "$image" --strength "$strength"
fi

"$@" >/dev/null
echo "$out (seed $seed)"
