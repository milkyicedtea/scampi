# AppRun hook, sourced before Scampi starts. Started through a link named
# scampi-cli, the AppImage runs the command-line tool instead of the desktop app:
#   ln -s /path/to/scampi-<version>-x86_64.AppImage ~/.local/bin/scampi-cli
case "${ARGV0##*/}" in
    scampi-cli) exec "$APPDIR/usr/bin/scampi-cli" "$@" ;;
esac
