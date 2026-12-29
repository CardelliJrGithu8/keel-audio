# wevtapi is the event log, which the runner reads for the machine's last resume from sleep
# (src/windows/resume_query.cpp); it is part of every Windows since Vista, N editions included.
keel_add_module(bench DEPENDS base WINDOWS_LIBS wevtapi)
