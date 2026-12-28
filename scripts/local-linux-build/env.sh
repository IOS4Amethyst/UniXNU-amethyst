# Settings of the local build scripts. Set these in your shell, or in ~/.config/amethyst-build.env (never in this repository).
[ ! -f "${AMETHYST_ENV:-$HOME/.config/amethyst-build.env}" ] || . "${AMETHYST_ENV:-$HOME/.config/amethyst-build.env}"
: "${AMETHYST_ROOT:?the project folder; the build works in \$AMETHYST_ROOT/.scratch}"
export AMETHYST_ROOT
AMETHYST_TOOLS=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd); export AMETHYST_TOOLS
# The board repository checkout whose scripts are used (default: the one these files are in).
export AMETHYST_BOARD=${AMETHYST_BOARD:-$(cd "$AMETHYST_TOOLS/../.." && pwd)}
