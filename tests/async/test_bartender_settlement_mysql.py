#!/usr/bin/env python3
"""Bartender fixed epic settlement: cap, alts, midnight, replay, accounts, races."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid

ROOT = Path(__file__).resolve().parents[2]


def main():
    if not os.environ.get("TEST_DB_HOST"):
        wrapper = ROOT / "tests/async/with_disposable_mariadb.sh"
        os.execv(str(wrapper), [str(wrapper), sys.executable, str(Path(__file__).resolve())])
    if os.environ["TEST_DB_HOST"] != "127.0.0.1" or int(os.environ["TEST_DB_PORT"]) in (3306, 3307):
        raise SystemExit("Use the owned disposable SQL wrapper on a random loopback port")
    database = "bartender_" + uuid.uuid4().hex
    env = dict(PATH=os.environ.get("PATH", "/usr/bin:/bin"), ENVIRONMENT="local",
               DB_HOST="127.0.0.1", DB_PORT=os.environ["TEST_DB_PORT"],
               DB_USER=os.environ["TEST_DB_USER"], DB_PASSWD=os.environ["TEST_DB_PASSWORD"],
               DB_NAME=database)
    env["DB_ALLOWED_TARGETS"] = "127.0.0.1/" + database
    env["MYSQL_PWD"] = env["DB_PASSWD"]
    mysql = [shutil.which("mysql"), "--protocol=tcp", "-h", "127.0.0.1", "-P", env["DB_PORT"],
             "-u", env["DB_USER"], "-N", "-B"]
    subprocess.run(mysql + ["-e", "CREATE DATABASE " + database +
                            " CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci"], env=env, check=True)
    subprocess.run(mysql + [database], input=(ROOT / "migrations/bootstrap_multithread_safe.sql").read_bytes(),
                   env=env, check=True, stdout=subprocess.DEVNULL)
    for arguments in (("adopt", "--kind", "fresh_bootstrap"), ("run",)):
        subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"), *arguments],
                       env=env, cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
    compiled = ROOT / "bin/tests"
    compiled.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="bartender-", dir=compiled) as temporary:
        binary = Path(temporary) / "harness"
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "src"),
                        "-I/usr/include/mysql", str(ROOT / "tests/async/bartender_settlement_mysql_harness.cpp"),
                        str(ROOT / "src/world/bartender_settlement.c"), "-o", str(binary),
                        "-lmysqlclient", "-lcrypto", "-pthread"], check=True)
        subprocess.run([str(binary)], env=env, check=True)


if __name__ == "__main__":
    main()
