"""Build and run the host test of components/serial_proto (DL-RS1A client, Modbus RTU master)
with MSVC, found as the HMI simulator finds it:  python firmware/tools/serial_proto_test.py"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "hmi_sim"))
import sim_build  # noqa: E402  (find_vs, vs_env, BUILD)

COMP = os.path.normpath(os.path.join(HERE, "..", "components", "serial_proto"))


def main():
    cl, devcmd = sim_build.find_vs()
    os.makedirs(sim_build.BUILD, exist_ok=True)
    env = sim_build.vs_env(devcmd)
    out = os.path.join(sim_build.BUILD, "serial_proto_test")
    os.makedirs(out, exist_ok=True)
    exe = os.path.join(out, "test_serial_proto.exe")
    srcs = [os.path.join(COMP, "test", "host", "test_serial_proto.c"),
            os.path.join(COMP, "dl_rs1a.c"),
            os.path.join(COMP, "modbus_rtu.c")]
    cmd = [cl, "/nologo", "/std:c17", "/W3", "/utf-8", "/D_CRT_SECURE_NO_WARNINGS",
           "/I" + os.path.join(COMP, "include"), "/I" + os.path.join(COMP, "test", "host"),
           "/Fo" + out + "\\", "/Fe" + exe] + srcs
    if subprocess.run(cmd, env=env).returncode:
        sys.exit("build failed")
    sys.exit(subprocess.run([exe]).returncode)


if __name__ == "__main__":
    main()
