# Drone Remote ID receiver, ported from LakeShark (components/apps/tui/ls_rid.c):
# ASTM F3411 Basic ID, Location, Authentication, Self ID, System and Operator
# ID messages and packs, from BLE service data (UUID 0xFFFA, app code 0x0D)
# and, added here, from a Wi-Fi beacon's vendor element. Receive-only; the
# table holds 32 aircraft for 60 s. Host-tested by test/run_rid_test.py.
idf_component_register(
    SRCS "ls_rid.c"
    INCLUDE_DIRS "include")
