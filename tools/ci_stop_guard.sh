# @req CI-9. Sourced as BASH_ENV by every bash a job starts once stop-on-red ran: after the stop, a `run:` step fails before its
# script runs, however short it is (ci_stop_watch.py's 1 s sweep only catches what is still running), unless it names SPARE.
if [ -e "${RUNNER_TEMP:-}/ci9-stop" ]; then
    if [ "${0-}" = ci-cpu ]; then guarded_script=${1-}; else guarded_script=${0-}; fi
    case $guarded_script in
        "$RUNNER_TEMP"/*.sh)
            if ! grep -q -e ci-trees -e ci9-stop -e 'ci_stop[.]py red' "$guarded_script" 2>/dev/null; then
                echo "::error::cancelled before it started: $(cat "$RUNNER_TEMP/ci9-stop")"
                exit 137
            fi ;;
    esac
    unset guarded_script
fi
