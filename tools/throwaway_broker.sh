# Sourced: a broker address and login of this run alone, in the variables a build could compile in. @req DEV-14
# The step that builds sources this and unsets them; the no-broker action sources it again and looks for the values in the
# image, so an unset that stops working fails with no real credential near a build. They follow the run's id: every job of a run agrees.
throwaway_hash=$(printf 'throwaway broker of run %s' "${GITHUB_RUN_ID:-local}" | sha256sum | cut -c1-48)
export PANEL_MQTT_URI="mqtts://throwaway-${throwaway_hash:0:16}.invalid:8883" \
       PANEL_MQTT_USER="throwaway-${throwaway_hash:16:16}" PANEL_MQTT_PASS="${throwaway_hash:32:16}"
unset throwaway_hash
