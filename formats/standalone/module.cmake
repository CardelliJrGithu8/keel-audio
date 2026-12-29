# formats/standalone: the standalone adapter (docs/PLUGIN_FORMATS.md §4). The one Edge module
# allowed to depend on devices (ADR-0002 rule 4).
keel_add_module(formats/standalone DIR "${KEEL_ROOT}/formats/standalone"
  DEPENDS base rt audio events state params processor devices)
