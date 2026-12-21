#!/usr/bin/env python3
"""Focused immutable migration manifest and success-last runner regressions."""

from __future__ import annotations

import gzip
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import migration_runner as runner  # noqa: E402


class FakeExecutor:
    def __init__(self, applied=None, fail_apply=False, fail_verify=False):
        self.rows = list(applied or [])
        self.fail_apply = fail_apply
        self.fail_verify = fail_verify
        self.events = []

    def acquire_lock(self): self.events.append("lock")
    def release_lock(self): self.events.append("unlock")
    def require_baseline(self, manifest): self.events.append("baseline")
    def applied(self): return list(self.rows)
    def apply(self, migration):
        """Trace an apply, or raise when the test asked this stage to fail."""
        self.events.append(f"apply:{migration.migration_id}")
        if self.fail_apply: raise runner.MigrationContractError("synthetic apply failure")
    def verify(self, migration):
        """Trace a verify, or raise when the test asked this stage to fail."""
        self.events.append(f"verify:{migration.migration_id}")
        if self.fail_verify: raise runner.MigrationContractError("synthetic verify failure")
    def record(self, migration, version):
        """Record one applied migration, tracing the call for order assertions."""
        self.events.append(f"record:{migration.migration_id}")
        self.rows.append(runner.AppliedMigration(
            migration.migration_id, migration.sequence, migration.description,
            migration.apply_checksum, migration.verify_checksum,
            migration.compatibility, version,
        ))


class ImmutableMigrationRunnerTest(unittest.TestCase):
    def test_online_racewar_analytics_scope_and_lock_mode(self):
        # The online mode is sealed to the manifest that ended at 0063.
        self.check_online_racewar_scope("online_racewar_analytics", 64,
                                        runner.ONLINE_RACEWAR_ANALYTICS_ID,
                                        runner.ONLINE_RACEWAR_ANALYTICS_TABLES)

    def test_online_racewar_observation_scope_and_lock_mode(self):
        # The online mode is sealed to the manifest that ended at 0064.
        self.check_online_racewar_scope("online_racewar_observation", 65,
                                        runner.ONLINE_RACEWAR_OBSERVATION_ID,
                                        runner.ONLINE_RACEWAR_OBSERVATION_TABLES)

    def test_online_racewar_bartender_scope_and_lock_mode(self):
        # The online mode is sealed to the manifest that ended at 0066.
        self.check_online_racewar_scope("online_racewar_bartender", 67,
                                        runner.ONLINE_RACEWAR_BARTENDER_ID,
                                        runner.ONLINE_RACEWAR_BARTENDER_TABLES)

    def test_online_account_news_scope_and_lock_mode(self):
        # The online mode is sealed to the manifest that ends at 0067.
        self.check_online_racewar_scope("online_account_news", 68,
                                        runner.ONLINE_ACCOUNT_NEWS_ID, ("accounts",))

    def check_online_racewar_scope(self, option, count, migration_id, tables):
        manifest = runner.load_manifest()
        manifest = runner.replace(manifest, migrations=manifest.migrations[:count])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, migration_id)
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, **{option: True})
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, **{option: True})
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, **{option: True})
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     **{option: True}, online_save_intent=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           **{option: True})
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql",
                                   side_effect=["11.8.6-MariaDB", *["InnoDB"] * len(tables), ""]) as sql:
                executor.apply(step)
                for index, table in enumerate(tables, 1):
                    self.assertIn(f"TABLE_NAME='{table}'", sql.call_args_list[index].args[0])
                payload = sql.call_args.args[1]
            self.assertTrue(payload.startswith(b"SET SESSION alter_algorithm='INSTANT';\n"
                                               b"SET SESSION lock_wait_timeout=1;\n"
                                               b"SET SESSION innodb_lock_wait_timeout=1;\n"))
            self.assertEqual(payload.count(b"'ALTER ONLINE TABLE "), len(tables))
            self.assertNotIn(b"'ALTER TABLE ", payload)
            self.assertEqual(payload.split(b"\n", 3)[3].replace(b"'ALTER ONLINE TABLE ", b"'ALTER TABLE "),
                             original)
            for response in (["10.11.14-MariaDB"], ["11.8.6-MariaDB", "MyISAM"],
                             ["11.8.6-MariaDB", *["InnoDB"] * len(tables),
                              runner.MigrationContractError("lock timeout")]):
                with mock.patch.object(executor, "sql", side_effect=response):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "acquire_lock"), \
                    mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-2]]), \
                    mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--" + option.replace("_", "-")], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_save_intent_scope_and_lock_mode(self):
        manifest = runner.load_manifest()
        # The online mode is sealed to the manifest that ended at 0062.
        manifest = runner.replace(manifest, migrations=manifest.migrations[:63])
        step = manifest.migrations[-1]
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_save_intent=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_save_intent=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_save_intent=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_save_intent=True, online_item_fields=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_save_intent=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='player_data'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" + original.replace(b"'ALTER TABLE player_data ",
                                                    b"'ALTER ONLINE TABLE player_data "))
            for response in (["10.11.14-MariaDB"], ["11.8.6-MariaDB", "MyISAM"],
                             ["11.8.6-MariaDB", "InnoDB", runner.MigrationContractError("lock timeout")]):
                with mock.patch.object(executor, "sql", side_effect=response):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "acquire_lock"), \
                    mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-2]]), \
                    mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-save-intent"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_pvp_encounters_scope_and_lock_mode(self):
        manifest = runner.load_manifest()
        # The online mode is sealed to the manifest that ended at 0065.
        manifest = runner.replace(manifest, migrations=manifest.migrations[:66])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, runner.ONLINE_PVP_ENCOUNTERS_ID)
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_pvp_encounters=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_pvp_encounters=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_pvp_encounters=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_pvp_encounters=True, online_racewar_observation=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_pvp_encounters=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", ""]) as sql:
                executor.apply(step)
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" + original)
            for response in (["10.11.14-MariaDB"],
                             ["11.8.6-MariaDB", runner.MigrationContractError("lock timeout")]):
                with mock.patch.object(executor, "sql", side_effect=response):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "acquire_lock"), \
                    mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-2]]), \
                    mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-pvp-encounters"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_zone_story_parts_scope_and_lock_mode(self):
        manifest = runner.load_manifest()
        # The online mode is sealed to the manifest that ended at 0061.
        manifest = runner.replace(manifest, migrations=manifest.migrations[:62])
        step = manifest.migrations[-1]
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_zone_story_parts=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_zone_story_parts=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_zone_story_parts=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_zone_story_parts=True, online_item_fields=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_zone_story_parts=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='zone_story_quest_state'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" + original)
            for response in (["10.11.14-MariaDB"], ["11.8.6-MariaDB", "MyISAM"],
                             ["11.8.6-MariaDB", "InnoDB", runner.MigrationContractError("lock timeout")]):
                with mock.patch.object(executor, "sql", side_effect=response):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "acquire_lock"), \
                    mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-2]]), \
                    mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-zone-story-parts"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_item_fields_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:61])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_item_fields=True)
            with mock.patch.dict(os.environ, {"DB_ALLOWED_TARGETS": ""}):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_item_fields=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_item_fields=True)
            for steps in (manifest.migrations[:-1], manifest.migrations + (manifest.migrations[-1],)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_item_fields=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_item_fields=True, online_quest_reward_count=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_item_fields=True)
            for step, algorithm in zip(manifest.migrations[-2:], (b"INPLACE", b"INSTANT")):
                original = step.apply_path.read_bytes()
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB"] + ["InnoDB"] * 6 + [""]) as sql:
                    executor.apply(step)
                    self.assertEqual(len(sql.call_args_list), 8)
                    self.assertEqual(sql.call_args.args[1],
                                     b"SET SESSION alter_algorithm='" + algorithm + b"';\n"
                                     b"SET SESSION lock_wait_timeout=1;\n"
                                     b"SET SESSION innodb_lock_wait_timeout=1;\n" +
                                     original.replace(b"'ALTER TABLE ", b"'ALTER ONLINE TABLE "))
                self.assertEqual(step.apply_path.read_bytes(), original)
                for response in (["10.11.14-MariaDB"], ["11.8.6-MariaDB", "MyISAM"],
                                 ["11.8.6-MariaDB"] + ["InnoDB"] * 6 +
                                 [runner.MigrationContractError("lock timeout")]):
                    with mock.patch.object(executor, "sql", side_effect=response):
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()
            # Reject an unapplied earlier migration before any database mutation.
            with mock.patch.object(executor, "acquire_lock"), mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-3]]), mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-item-fields"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def make_production_backup(self, directory: Path, database: str = "duris") -> Path:
        path = directory / "production.sql.gz"
        payload = (
            f"CREATE DATABASE `{database}`;\nUSE `{database}`;\n"
            "CREATE TABLE `accounts` (id INT);\n"
            "CREATE TABLE `player_data` (id INT);\n"
            "CREATE TABLE `ships` (id INT);\n"
        ).encode()
        with gzip.open(path, "wb") as backup:
            backup.write(payload)
        path.chmod(0o600)
        return path

    def make_manifest(self, directory: Path, count: int = 2) -> Path:
        """Build a synthetic migration manifest with real files and checksums.

        Lets the rejection tests mutate one field at a time against a manifest that
        would otherwise load cleanly.
        """
        immutable = directory / "immutable"
        immutable.mkdir(parents=True)
        items = []
        for sequence in range(1, count + 1):
            migration_id = f"{sequence:04d}_synthetic_step"
            apply_name = f"immutable/{migration_id}.sql"
            verify_name = f"immutable/{migration_id}.sh"
            apply_path = directory / apply_name
            verify_path = directory / verify_name
            apply_path.write_text(f"SELECT {sequence};\n")
            verify_path.write_text("#!/usr/bin/env bash\nexit 0\n")
            items.append({
                "id": migration_id, "sequence": sequence,
                "description": f"synthetic step {sequence}", "apply": apply_name,
                "apply_checksum": runner.checksum(apply_path.read_bytes()),
                "verify": verify_name,
                "verify_checksum": runner.checksum(verify_path.read_bytes()),
                "compatibility": "mysql8-mariadb10",
            })
        manifest = {
            "manifest_version": 1, "runner_version": 1,
            "baseline": {"id": "test-baseline-0001", "required_table_count": 2,
                         "required_table_fingerprint":
                             runner.table_fingerprint(["alpha", "beta"]),
                         "required_tables": ["alpha", "beta"]},
            "migrations": items,
        }
        path = directory / "migration_manifest.json"
        path.write_text(json.dumps(manifest))
        return path

    def test_canonical_manifest_keeps_baseline_and_orders_immutable_steps(self):
        """The shipped manifest still describes the sealed baseline and first steps.

        The 170-table Session 11 baseline and its fingerprint must not move, and the
        immutable migrations must stay in recorded order. Tables created by immutable
        migrations are excluded before comparing against that baseline inventory.
        """
        manifest = runner.load_manifest()
        self.assertEqual(manifest.required_table_count, 170)
        self.assertEqual(len(manifest.required_tables), 170)
        self.assertEqual(
            [(step.migration_id, step.verifier("mariadb-11.8").name)
             for step in manifest.migrations if step.engine_verifiers],
            [("0031_economy_accounting", "0031_economy_accounting_mariadb_11_8.sh"),
             ("0032_economic_baseline", "0032_economic_baseline_mariadb_11_8.sh")])
        self.assertEqual(manifest.migrations[0].migration_id,
                         "0001_lookup_dataset_state")
        self.assertEqual(manifest.migrations[1].migration_id,
                         "0002_player_item_metadata_uniqueness")
        self.assertEqual(manifest.migrations[2].migration_id,
                         "0003_season_reset_state")
        self.assertEqual(manifest.migrations[3].migration_id,
                         "0004_server_reboots")
        self.assertEqual(manifest.migrations[4].migration_id,
                         "0005_level_cap_singleton")
        self.assertEqual(manifest.migrations[5].migration_id,
                         "0006_kingdom_realms")
        self.assertEqual(manifest.migrations[6].migration_id,
                         "0007_pkill_event_stamp_contract")
        self.assertEqual(manifest.migrations[7].migration_id,
                         "0008_statistics_date_index")
        self.assertEqual(manifest.migrations[8].migration_id,
                         "0009_kingdom_garrison")
        self.assertEqual(len(manifest.required_table_fingerprint), 64)
        lifecycle = json.loads(
            (ROOT / "migrations/data_lifecycle_manifest.json").read_text()
        )
        tables = [entry["locator"] for entry in lifecycle["entries"]
                  if entry["kind"] == "database_table"]
        import validate_data_lifecycle as inventory
        post_baseline = inventory.schema_tables(tuple(
            item.apply_path for item in manifest.migrations)) - set(manifest.required_tables)
        self.assertEqual(set(tables), set(manifest.required_tables) | post_baseline)
        baseline_tables = [table for table in tables if table not in post_baseline]
        self.assertEqual(len(baseline_tables), manifest.required_table_count)
        self.assertEqual(runner.table_fingerprint(baseline_tables),
                         manifest.required_table_fingerprint)
        self.assertEqual(set(baseline_tables), set(manifest.required_tables))

    def test_manifest_rejects_duplicate_reorder_checksum_and_symlink(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            path = self.make_manifest(directory)
            value = json.loads(path.read_text())

            duplicate = dict(value)
            duplicate["migrations"] = value["migrations"] + [value["migrations"][0]]
            path.write_text(json.dumps(duplicate))
            with self.assertRaisesRegex(runner.MigrationContractError,
                                        "duplicate|sequence"):
                runner.load_manifest(path)

            path.write_text(json.dumps(value))
            value["migrations"][1]["sequence"] = 3
            path.write_text(json.dumps(value))
            with self.assertRaisesRegex(runner.MigrationContractError, "reordered"):
                runner.load_manifest(path)

            path = self.make_manifest(directory := Path(temporary) / "hash")
            value = json.loads(path.read_text())
            value["migrations"][0]["apply_checksum"] = "0" * 64
            path.write_text(json.dumps(value))
            with self.assertRaisesRegex(runner.MigrationContractError, "checksum"):
                runner.load_manifest(path)

            path = self.make_manifest(directory := Path(temporary) / "link")
            target = directory / "immutable/0001_synthetic_step.sql"
            real = directory / "real.sql"
            target.rename(real)
            target.symlink_to(real)
            with self.assertRaisesRegex(runner.MigrationContractError,
                                        "cannot read|escapes"):
                runner.load_manifest(path)

    def test_engine_verifier_is_sealed_and_chosen_only_for_its_engine(self):
        """A migration's verifier for MariaDB 11.8 is checksummed like a sealed one and
        replaces the sealed verifier on 11.8 only; the history keeps the sealed checksum."""
        self.assertEqual(runner.engine_of("11.8.6-MariaDB-0ubuntu1"), "mariadb-11.8")
        for other in ("10.11.14-MariaDB-0ubuntu0.24.04.1", "8.0.39", "11.4.5-MariaDB"):
            self.assertEqual(runner.engine_of(other), "")
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            path = self.make_manifest(directory)
            engine_path = directory / "immutable/0002_synthetic_step_mariadb_11_8.sh"
            engine_path.write_text("#!/usr/bin/env bash\nexit 0\n")
            entry = {"migration": "0002_synthetic_step", "engine": "mariadb-11.8",
                     "verify": "immutable/0002_synthetic_step_mariadb_11_8.sh",
                     "verify_checksum": runner.checksum(engine_path.read_bytes())}
            value = json.loads(path.read_text())
            value["engine_verifiers"] = [entry]
            path.write_text(json.dumps(value))
            step = runner.load_manifest(path).migrations[1]
            self.assertEqual(step.verifier("mariadb-11.8"), engine_path)
            self.assertEqual(step.verifier(""), step.verify_path)
            self.assertEqual(step.verify_checksum,
                             value["migrations"][1]["verify_checksum"])
            for field, wrong, error in (
                    ("verify_checksum", "0" * 64, "checksum"),
                    ("engine", "mariadb-12.0", "names no migration or engine"),
                    ("migration", "0009_synthetic_step", "names no migration or engine"),
                    ("verify", "immutable/0001_synthetic_step_mariadb_11_8.sh", "path")):
                value["engine_verifiers"] = [dict(entry, **{field: wrong})]
                path.write_text(json.dumps(value))
                with self.assertRaisesRegex(runner.MigrationContractError, error):
                    runner.load_manifest(path)
            value["engine_verifiers"] = [entry, entry]
            path.write_text(json.dumps(value))
            with self.assertRaisesRegex(runner.MigrationContractError, "names no migration"):
                runner.load_manifest(path)

    def test_apply_verify_record_order_failure_resume_and_noop(self):
        with tempfile.TemporaryDirectory() as temporary:
            manifest = runner.load_manifest(self.make_manifest(Path(temporary)))
            failing = FakeExecutor(fail_verify=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "verify"):
                runner.run_pending(manifest, failing)
            self.assertNotIn("record:0001_synthetic_step", failing.events)
            self.assertEqual(failing.events[-1], "unlock")

            resumed = FakeExecutor()
            self.assertEqual(runner.run_pending(manifest, resumed),
                             ["0001_synthetic_step", "0002_synthetic_step"])
            self.assertLess(resumed.events.index("apply:0001_synthetic_step"),
                            resumed.events.index("verify:0001_synthetic_step"))
            self.assertLess(resumed.events.index("verify:0001_synthetic_step"),
                            resumed.events.index("record:0001_synthetic_step"))
            replay = FakeExecutor(resumed.rows)
            self.assertEqual(runner.run_pending(manifest, replay), [])
            self.assertFalse(any(event.startswith("apply:") for event in replay.events))

    def test_applied_history_edit_and_reorder_fail_before_apply(self):
        with tempfile.TemporaryDirectory() as temporary:
            manifest = runner.load_manifest(self.make_manifest(Path(temporary)))
            first = manifest.migrations[0]
            edited = runner.AppliedMigration(first.migration_id, first.sequence,
                                             "edited description", first.apply_checksum,
                                             first.verify_checksum, first.compatibility, 1)
            executor = FakeExecutor([edited])
            with self.assertRaisesRegex(runner.MigrationContractError, "edited"):
                runner.run_pending(manifest, executor)
            self.assertFalse(any(event.startswith("apply:") for event in executor.events))

    def test_history_head_detects_trailing_deletion(self):
        row = runner.AppliedMigration("0001_test", 1, "test", "1" * 64,
                                      "2" * 64, "mysql8", 1)
        head = runner.history_checksum([row])
        runner.validate_history_state([row], 1, head)
        with self.assertRaisesRegex(runner.MigrationContractError, "head/count"):
            runner.validate_history_state([], 1, head)

    def test_table_fingerprint_is_exact_and_order_independent(self):
        self.assertEqual(runner.table_fingerprint(["beta", "alpha"]),
                         runner.table_fingerprint(["alpha", "beta"]))
        with self.assertRaisesRegex(runner.MigrationContractError, "inventory"):
            runner.table_fingerprint(["alpha", "alpha"])
        with self.assertRaisesRegex(runner.MigrationContractError, "inventory"):
            runner.table_fingerprint(["bad-name"])

    def test_target_safety_rejects_production_before_mysql(self):
        manifest = runner.load_manifest()
        production = {"ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
                      "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x"}
        with mock.patch.dict(os.environ, production, clear=True):
            with self.assertRaisesRegex(runner.MigrationContractError, "not confirmed"):
                runner.MysqlExecutor(manifest)

        cases = (
            {"ENVIRONMENT": "test", "DB_HOST": "database.internal",
             "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x"},
            {"ENVIRONMENT": "test", "DB_HOST": "127.0.0.1",
             "DB_NAME": "duris_prod", "DB_USER": "x", "DB_PASSWD": "x"},
        )
        for environment in cases:
            with mock.patch.dict(os.environ, environment, clear=True):
                with self.assertRaisesRegex(runner.MigrationContractError,
                                            "non-production"):
                    runner.MysqlExecutor(manifest)

    def test_production_run_requires_exact_target_backup_allowlist_and_quiescence(self):
        manifest = runner.load_manifest()
        with tempfile.TemporaryDirectory() as temporary:
            backup = self.make_production_backup(Path(temporary))
            environment = {
                "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
                "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
                "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
            }
            with mock.patch.dict(os.environ, environment, clear=True):
                executor = runner.MysqlExecutor(
                    manifest, "127.0.0.1/duris", backup)
                self.assertTrue(executor.production)
                with mock.patch.object(executor, "sql", return_value="0"):
                    executor.require_quiescent()
                with mock.patch.object(executor, "sql", return_value="1"), \
                        self.assertRaisesRegex(runner.MigrationContractError,
                                              "every other database connection"):
                    executor.require_quiescent()

                with self.assertRaisesRegex(runner.MigrationContractError, "not confirmed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/other", backup)
                with self.assertRaisesRegex(runner.MigrationContractError,
                                            "validated backup"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris")

                environment["DB_ALLOWED_TARGETS"] = "127.0.0.1/other"
                with mock.patch.dict(os.environ, environment, clear=True), \
                        self.assertRaisesRegex(runner.MigrationContractError,
                                              "not allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup)

    def test_production_backup_rejects_unsafe_mode_and_wrong_database(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            backup = self.make_production_backup(directory)
            backup.chmod(0o644)
            with self.assertRaisesRegex(runner.MigrationContractError, "owner-only"):
                runner.validate_production_backup(backup, "duris")
            backup.chmod(0o600)
            with self.assertRaisesRegex(runner.MigrationContractError,
                                        "does not identify"):
                runner.validate_production_backup(backup, "other")

    def test_online_level_cap_preserves_sealed_sql_and_rejects_other_steps(self):
        manifest = runner.load_manifest()
        # This narrowly authorized mode is permanently pinned to migration 0039.
        manifest = runner.replace(manifest, migrations=tuple(
            step for step in manifest.migrations if step.sequence <= 39))
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, True)
            with mock.patch.object(executor, "sql", side_effect=[
                    "11.8.6-MariaDB-5ubuntu0.1", "InnoDB", ""]) as sql:
                executor.apply(manifest.migrations[-1])
                payload = sql.call_args.args[1]
                self.assertTrue(payload.endswith(manifest.migrations[-1].apply_path.read_bytes()))
                self.assertIn(b"alter_algorithm='INSTANT'", payload)
                self.assertIn(b"lock_wait_timeout=1", payload)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
            for answers in (["8.0.39"], ["11.8.6-MariaDB", "MyISAM"]):
                with mock.patch.object(executor, "sql", side_effect=answers) as sql:
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(manifest.migrations[-1])
                    self.assertFalse(any(len(call.args) > 1 for call in sql.call_args_list))
            with mock.patch.object(executor, "sql", side_effect=[
                    "11.8.6-MariaDB", "InnoDB", runner.MigrationContractError("lock timeout")]), \
                    mock.patch.object(executor, "record") as record:
                with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                    executor.apply(manifest.migrations[-1])
                record.assert_not_called()

    def test_online_level_cap_keeps_production_authorization_and_manifest_guards(self):
        manifest = runner.load_manifest()
        # This narrowly authorized mode is permanently pinned to migration 0039.
        manifest = runner.replace(manifest, migrations=tuple(
            step for step in manifest.migrations if step.sequence <= 39))
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, True)
            changed = runner.replace(manifest, migrations=manifest.migrations[:-1])
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(changed, "127.0.0.1/duris", backup, True)
            changed = runner.replace(manifest, migrations=manifest.migrations[:-1] + (
                runner.replace(manifest.migrations[-1], apply_checksum="0" * 64),))
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(changed, "127.0.0.1/duris", backup, True)
            # A later schema head needs its own reviewed online mode.
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.load_manifest(), "127.0.0.1/duris", backup, True)
            normal = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup)
            with mock.patch.object(normal, "sql", return_value="9") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "every other"):
                    normal.apply(manifest.migrations[-1])
                self.assertEqual(sql.call_count, 1)

    def test_normal_and_online_migrations_keep_lock_client_open_until_release(self):
        manifest = runner.load_manifest()
        # Exercise the current online mode; older modes share this lock path.
        manifest = runner.replace(manifest, migrations=tuple(
            step for step in manifest.migrations if step.sequence <= 40))
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.dict(os.environ, environment, clear=True):
            directory = Path(temporary)
            backup = self.make_production_backup(directory)
            client = directory / "lock_client.py"
            client.write_text("import sys\n"
                              "assert 'GET_LOCK' in sys.stdin.readline()\n"
                              "print('1\\t123', flush=True)\n"
                              "for line in sys.stdin:\n"
                              "    assert 'IS_USED_LOCK' in line\n"
                              "    print('1', flush=True)\n")
            for online in (False, True):
                executor = runner.MysqlExecutor(
                    manifest, "127.0.0.1/duris", backup, online_combat_outcome_allies=online)
                executor.command = [sys.executable, str(client)]
                try:
                    executor.acquire_lock()
                    process = executor.lock_process
                    self.assertEqual(executor.lock_connection_id, 123)
                    self.assertIsNone(process.poll())
                    executor.require_lock()
                    with mock.patch.object(executor, "sql", return_value="0"):
                        executor.require_quiescent()
                    process.kill()
                    process.wait()
                    with self.assertRaisesRegex(runner.MigrationContractError,
                                                "lock connection was lost"):
                        executor.require_lock()
                finally:
                    executor.release_lock()
                self.assertIsNone(executor.lock_process)
                self.assertEqual(executor.lock_connection_id, 0)

    def test_online_combat_allies_scope_and_authorization(self):
        manifest = runner.load_manifest()
        manifest = runner.replace(manifest, migrations=manifest.migrations[:40])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, \
                mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup),
                                 ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path,
                                         online_combat_outcome_allies=True)
            for changed in (
                    runner.replace(manifest, migrations=manifest.migrations[:-1]),
                    runner.replace(manifest, migrations=manifest.migrations +
                                   (manifest.migrations[-1],)),
                    runner.replace(manifest, migrations=manifest.migrations[:-1] + (
                        runner.replace(manifest.migrations[-1], apply_checksum="0" * 64),)),
                    runner.replace(manifest, migrations=manifest.migrations[:-1] + (
                        runner.replace(manifest.migrations[-1], verify_checksum="0" * 64),))):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(changed, "127.0.0.1/duris", backup,
                                         online_combat_outcome_allies=True)
            with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"), \
                    self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_combat_outcome_allies=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, True, True)
            executor = runner.MysqlExecutor(
                manifest, "127.0.0.1/duris", backup, online_combat_outcome_allies=True)
            with mock.patch.object(executor, "sql", side_effect=[
                    "11.8.6-MariaDB-5ubuntu0.1", "InnoDB", ""]) as sql:
                executor.apply(manifest.migrations[-1])
                self.assertIn("TABLE_NAME='combat_outcome'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" +
                                 manifest.migrations[-1].apply_path.read_bytes())
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
            with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"), \
                    mock.patch.object(executor, "sql", side_effect=[
                        "11.8.6-MariaDB", "InnoDB"]) as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                    executor.apply(manifest.migrations[-1])
                self.assertEqual(sql.call_count, 2)
            executor.lock_process = mock.Mock()
            executor.lock_process.poll.return_value = 1
            with self.assertRaisesRegex(runner.MigrationContractError, "lock connection was lost"):
                executor.sql("SELECT 1;")
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-combat-outcome-allies"],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_player_updates_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:43])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_player_updates=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_player_updates=True)
            for steps in (manifest.migrations[:-1], current.migrations,
                          manifest.migrations + (manifest.migrations[-1],)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_player_updates=True)
            with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_player_updates=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_player_updates=True)
            for step in manifest.migrations[-2:]:
                original = step.apply_path.read_bytes()
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                    executor.apply(step)
                    payload = sql.call_args.args[1]
                    self.assertIn(b"lock_wait_timeout=1;", payload)
                    self.assertIn(b"innodb_lock_wait_timeout=1;", payload)
                    if step.sequence == 42:
                        self.assertIn(b"alter_algorithm='COPY'", payload)
                        self.assertTrue(payload.endswith(original.replace(
                            b"'ALTER TABLE player_data '", b"'ALTER ONLINE TABLE player_data '")))
                    else:
                        self.assertIn(b"alter_algorithm='INSTANT'", payload)
                        self.assertTrue(payload.endswith(original))
                self.assertEqual(step.apply_path.read_bytes(), original)
                for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                    with mock.patch.object(executor, "sql", side_effect=[version, engine]) as sql:
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
                        self.assertLessEqual(sql.call_count, 2)
                with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"):
                    with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB"]):
                        with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                            executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-player-updates"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_outbox_expectations_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:50])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, "0050_critical_outbox_expectations")
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_outbox_expectations=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_outbox_expectations=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_outbox_expectations=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_outbox_expectations=True, online_divine_boon=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_outbox_expectations=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='critical_operation_inbox'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" + original)
            self.assertEqual(step.apply_path.read_bytes(), original)
            for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                with mock.patch.object(executor, "sql", side_effect=[version, engine]):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                    runner.MigrationContractError("lock timeout")]):
                with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                    executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-outbox-expectations"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_pwipe_roster_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:53])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, "0052_pwipe_roster_checkpoint")
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_pwipe_roster=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_pwipe_roster=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_pwipe_roster=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_pwipe_roster=True, online_divine_boon=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_pwipe_roster=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='season_reset_state'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" +
                                 original.replace(b"'ALTER TABLE ", b"'ALTER ONLINE TABLE "))
            self.assertEqual(step.apply_path.read_bytes(), original)
            for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                with mock.patch.object(executor, "sql", side_effect=[version, engine]):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                    runner.MigrationContractError("lock timeout")]):
                with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                    executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-pwipe-roster"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_chest_frag_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:58])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            if len(current.migrations) > 58:
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(current, "127.0.0.1/duris", backup, online_chest_frag=True)
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_chest_frag=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_chest_frag=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_chest_frag=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_chest_frag=True)
            for step, tables, algorithm in (
                    (manifest.migrations[-2], ("private_chests", "private_chest_log"), b"INPLACE"),
                    (manifest.migrations[-1], ("level_cap",), b"INSTANT")):
                original = step.apply_path.read_bytes()
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB"] +
                                       ["InnoDB"] * len(tables) + [""]) as sql:
                    executor.apply(step)
                    payload = sql.call_args.args[1]
                    self.assertIn(b"alter_algorithm='" + algorithm + b"'", payload)
                    self.assertIn(b"lock_wait_timeout=1", payload)
                    self.assertIn(b"innodb_lock_wait_timeout=1", payload)
                    for table in tables:
                        self.assertIn(f"ALTER ONLINE TABLE {table} ".encode(), payload)
                    self.assertEqual(step.apply_path.read_bytes(), original)
                for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                    with mock.patch.object(executor, "sql", side_effect=[version, engine]):
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB"] +
                                       ["InnoDB"] * len(tables) + [runner.MigrationContractError("lock timeout")]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                        executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()

    def test_online_world_quest_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:56])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, "0055_world_quest_recovery")
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_world_quest=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_world_quest=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1]),
                                     "127.0.0.1/duris", backup, online_world_quest=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_world_quest=True, online_divine_boon=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_world_quest=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='player_data'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" +
                                 original.replace(b"'ALTER TABLE ", b"'ALTER ONLINE TABLE "))
            self.assertEqual(step.apply_path.read_bytes(), original)
            for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                with mock.patch.object(executor, "sql", side_effect=[version, engine]):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                    runner.MigrationContractError("lock timeout")]):
                with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                    executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-world-quest"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_quest_reward_count_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:59])
        step = manifest.migrations[-1]
        self.assertEqual(step.migration_id, "0058_world_quest_reward_count")
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_quest_reward_count=True)
            with mock.patch.dict(os.environ, {"DB_ALLOWED_TARGETS": ""}):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                         online_quest_reward_count=True)
            for field in ("apply_checksum", "verify_checksum"):
                steps = manifest.migrations[:-1] + (runner.replace(step, **{field: "0" * 64}),)
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_quest_reward_count=True)
            for steps in (manifest.migrations[:-1], manifest.migrations + (step,)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_quest_reward_count=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_quest_reward_count=True, online_world_quest=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                           online_quest_reward_count=True)
            original = step.apply_path.read_bytes()
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                executor.apply(step)
                self.assertIn("TABLE_NAME='player_data'", sql.call_args_list[1].args[0])
                self.assertEqual(sql.call_args.args[1],
                                 b"SET SESSION alter_algorithm='INSTANT';\n"
                                 b"SET SESSION lock_wait_timeout=1;\n"
                                 b"SET SESSION innodb_lock_wait_timeout=1;\n" +
                                 original.replace(b"'ALTER TABLE ", b"'ALTER ONLINE TABLE "))
            self.assertEqual(step.apply_path.read_bytes(), original)
            for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                with mock.patch.object(executor, "sql", side_effect=[version, engine]):
                    with self.assertRaises(runner.MigrationContractError):
                        executor.apply(step)
            with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                    runner.MigrationContractError("lock timeout")]):
                with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                    executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-2])
                sql.assert_not_called()
            # A pending earlier migration must fail before applying any SQL.
            with mock.patch.object(executor, "acquire_lock"), \
                    mock.patch.object(executor, "release_lock"), \
                    mock.patch.object(executor, "require_baseline"), \
                    mock.patch.object(executor, "applied", return_value=[
                        runner.AppliedMigration(item.migration_id, item.sequence, item.description,
                                                item.apply_checksum, item.verify_checksum,
                                                item.compatibility, manifest.runner_version)
                        for item in manifest.migrations[:-2]]), \
                    mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    runner.run_pending(manifest, executor)
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-quest-reward-count"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_divine_trade_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:52])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_divine_trade=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_divine_trade=True)
            for steps in (manifest.migrations[:-1], manifest.migrations + (manifest.migrations[-1],)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_divine_trade=True)
            with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_divine_trade=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_divine_trade=True, online_divine_boon=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_divine_trade=True)
            for step in manifest.migrations[-2:]:
                original = step.apply_path.read_bytes()
                expected = original.replace(b"'ALTER TABLE ", b"'ALTER ONLINE TABLE ")
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", "InnoDB", ""]) as sql:
                    executor.apply(step)
                    self.assertIn("TABLE_NAME='artifact_domain_state'", sql.call_args_list[1].args[0])
                    self.assertIn("TABLE_NAME='guilds'", sql.call_args_list[2].args[0])
                    self.assertEqual(sql.call_args.args[1],
                                     b"SET SESSION alter_algorithm='INSTANT';\n"
                                     b"SET SESSION lock_wait_timeout=1;\n"
                                     b"SET SESSION innodb_lock_wait_timeout=1;\n" + expected)
                self.assertEqual(step.apply_path.read_bytes(), original)
                for responses in (["10.11.14-MariaDB"], ["11.8.6-MariaDB", "MyISAM"],
                                  ["11.8.6-MariaDB", "InnoDB", "MyISAM"]):
                    with mock.patch.object(executor, "sql", side_effect=responses):
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
                with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"), \
                        mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", "InnoDB"]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                        executor.apply(step)
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", "InnoDB",
                        runner.MigrationContractError("lock timeout")]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                        executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-divine-trade"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_divine_boon_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:49])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_divine_boon=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_divine_boon=True)
            for steps in (manifest.migrations[:-1], manifest.migrations + (manifest.migrations[-1],)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_divine_boon=True)
            with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_divine_boon=True)
            with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                     online_divine_boon=True, online_artifact_rejections=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_divine_boon=True)
            for step in manifest.migrations[-2:]:
                original = step.apply_path.read_bytes()
                expected = original if step.sequence == 48 else original.replace(
                    b"'ALTER TABLE player_data ", b"'ALTER ONLINE TABLE player_data ")
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                    executor.apply(step)
                    self.assertIn("TABLE_NAME='player_data'", sql.call_args_list[1].args[0])
                    self.assertEqual(sql.call_args.args[1],
                                     b"SET SESSION alter_algorithm='INSTANT';\n"
                                     b"SET SESSION lock_wait_timeout=1;\n"
                                     b"SET SESSION innodb_lock_wait_timeout=1;\n" + expected)
                self.assertEqual(step.apply_path.read_bytes(), original)
                for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                    with mock.patch.object(executor, "sql", side_effect=[version, engine]) as sql:
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
                        self.assertLessEqual(sql.call_count, 2)
                with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"), \
                        mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB"]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                        executor.apply(step)
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                        runner.MigrationContractError("lock timeout")]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                        executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-divine-boon"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_artifact_pvp_scope_and_lock_mode(self):
        current = runner.load_manifest()
        manifest = runner.replace(current, migrations=current.migrations[:45])
        environment = {
            "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
            "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
        }
        with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
            backup = self.make_production_backup(Path(temporary))
            for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                with self.assertRaises(runner.MigrationContractError):
                    runner.MysqlExecutor(manifest, target, path, online_artifact_pvp=True)
            for index in (-2, -1):
                for field in ("apply_checksum", "verify_checksum"):
                    steps = list(manifest.migrations)
                    steps[index] = runner.replace(steps[index], **{field: "0" * 64})
                    with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                        runner.MysqlExecutor(runner.replace(manifest, migrations=tuple(steps)),
                                             "127.0.0.1/duris", backup, online_artifact_pvp=True)
            for steps in (manifest.migrations[:-1], current.migrations,
                          manifest.migrations + (manifest.migrations[-1],)):
                with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                    runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                         "127.0.0.1/duris", backup, online_artifact_pvp=True)
            with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"):
                with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                    runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_artifact_pvp=True)
            executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, online_artifact_pvp=True)
            for step, table, algorithm in zip(manifest.migrations[-2:],
                                             ("artifact_domain_state", "pkill_info"),
                                             (b"NOCOPY", b"INSTANT")):
                original = step.apply_path.read_bytes()
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                    executor.apply(step)
                    payload = sql.call_args.args[1]
                    self.assertIn(f"TABLE_NAME='{table}'", sql.call_args_list[1].args[0])
                    self.assertIn(b"lock_wait_timeout=1;", payload)
                    self.assertIn(b"innodb_lock_wait_timeout=1;", payload)
                    self.assertIn(b"alter_algorithm='" + algorithm + b"'", payload)
                    self.assertTrue(payload.endswith(original.replace(
                        b"'ALTER TABLE ", b"'ALTER ONLINE TABLE ")))
                self.assertEqual(step.apply_path.read_bytes(), original)
                for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                    with mock.patch.object(executor, "sql", side_effect=[version, engine]) as sql:
                        with self.assertRaises(runner.MigrationContractError):
                            executor.apply(step)
                        self.assertLessEqual(sql.call_count, 2)
                with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"):
                    with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB"]):
                        with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                            executor.apply(step)
                with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                        runner.MigrationContractError("lock timeout")]):
                    with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                        executor.apply(step)
            with mock.patch.object(executor, "sql") as sql:
                with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                    executor.apply(manifest.migrations[-3])
                sql.assert_not_called()
        result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                 "inspect", "--online-artifact-pvp"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("requires run", result.stderr)

    def test_online_nexus_and_artifact_rejections_scope_and_lock_mode(self):
        current = runner.load_manifest()
        for count, option, table in (
                (46, "online_nexus_phase1", "nexus_stones"),
                (47, "online_artifact_rejections", "artifact_domain_state")):
            with self.subTest(option=option):
                manifest = runner.replace(current, migrations=current.migrations[:count])
                environment = {
                    "ENVIRONMENT": "production", "DB_HOST": "127.0.0.1",
                    "DB_NAME": "duris", "DB_USER": "x", "DB_PASSWD": "x",
                    "DB_ALLOWED_TARGETS": "127.0.0.1/duris",
                }
                with tempfile.TemporaryDirectory() as temporary, mock.patch.dict(os.environ, environment, clear=True):
                    backup = self.make_production_backup(Path(temporary))
                    for target, path in ((None, backup), ("127.0.0.1/other", backup), ("127.0.0.1/duris", None)):
                        with self.assertRaises(runner.MigrationContractError):
                            runner.MysqlExecutor(manifest, target, path, **{option: True})
                    for field in ("apply_checksum", "verify_checksum"):
                        changed = runner.replace(manifest.migrations[-1], **{field: "0" * 64})
                        with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                            runner.MysqlExecutor(runner.replace(manifest, migrations=manifest.migrations[:-1] + (changed,)),
                                                 "127.0.0.1/duris", backup, **{option: True})
                    for steps in (manifest.migrations[:-1], manifest.migrations + (manifest.migrations[-1],)):
                        with self.assertRaisesRegex(runner.MigrationContractError, "reviewed production"):
                            runner.MysqlExecutor(runner.replace(manifest, migrations=steps),
                                                 "127.0.0.1/duris", backup, **{option: True})
                    with mock.patch.dict(os.environ, DB_ALLOWED_TARGETS="127.0.0.1/other"):
                        with self.assertRaisesRegex(runner.MigrationContractError, "allow-listed"):
                            runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, **{option: True})
                    with self.assertRaisesRegex(runner.MigrationContractError, "select only one"):
                        runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup,
                                             **{option: True}, online_artifact_pvp=True)
                    executor = runner.MysqlExecutor(manifest, "127.0.0.1/duris", backup, **{option: True})
                    step = manifest.migrations[-1]
                    original = step.apply_path.read_bytes()
                    with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB", ""]) as sql:
                        executor.apply(step)
                        payload = sql.call_args.args[1]
                        self.assertIn(f"TABLE_NAME='{table}'", sql.call_args_list[1].args[0])
                        self.assertIn(b"lock_wait_timeout=1;", payload)
                        self.assertIn(b"innodb_lock_wait_timeout=1;", payload)
                        expected = original
                        if count == 47:
                            expected = original.replace(b"'ALTER TABLE artifact_domain_state ",
                                                        b"'ALTER ONLINE TABLE artifact_domain_state ")
                        self.assertIn(b"alter_algorithm='INSTANT';", payload)
                        self.assertTrue(payload.endswith(expected))
                    for version, engine in (("10.11.14-MariaDB", "InnoDB"), ("11.8.6-MariaDB", "MyISAM")):
                        with mock.patch.object(executor, "sql", side_effect=[version, engine]) as sql:
                            with self.assertRaises(runner.MigrationContractError):
                                executor.apply(step)
                            self.assertLessEqual(sql.call_count, 2)
                    with mock.patch.object(runner, "read_regular", return_value=b"SELECT 1;"), \
                            mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB"]):
                        with self.assertRaisesRegex(runner.MigrationContractError, "checksum changed"):
                            executor.apply(step)
                    with mock.patch.object(executor, "sql", side_effect=["11.8.6-MariaDB", "InnoDB",
                            runner.MigrationContractError("lock timeout")]):
                        with self.assertRaisesRegex(runner.MigrationContractError, "lock timeout"):
                            executor.apply(step)
                    with mock.patch.object(executor, "sql") as sql:
                        with self.assertRaisesRegex(runner.MigrationContractError, "only reviewed"):
                            executor.apply(manifest.migrations[-2])
                        sql.assert_not_called()
                result = subprocess.run([sys.executable, str(ROOT / "scripts/migration_runner.py"),
                                         "inspect", "--" + option.replace("_", "-")], capture_output=True, text=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn("requires run", result.stderr)

    def test_online_combat_allies_records_only_after_apply_and_verify(self):
        manifest = runner.load_manifest()
        manifest = runner.replace(manifest, migrations=manifest.migrations[:40])
        prior = [runner.AppliedMigration(
            step.migration_id, step.sequence, step.description, step.apply_checksum,
            step.verify_checksum, step.compatibility, manifest.runner_version)
            for step in manifest.migrations[:-1]]
        for failure in ("apply", "verify"):
            executor = FakeExecutor(list(prior), **{f"fail_{failure}": True})
            with self.assertRaises(runner.MigrationContractError):
                runner.run_pending(manifest, executor)
            self.assertEqual(executor.rows, prior)
            self.assertFalse(any(event.startswith("record:") for event in executor.events))
            self.assertEqual(executor.events[-1], "unlock")
        executor = FakeExecutor(list(prior))
        self.assertEqual(runner.run_pending(manifest, executor), ["0040_combat_outcome_allies"])
        self.assertEqual(runner.run_pending(manifest, executor), [])

    def test_socket_adapter_keeps_no_defaults_first_and_overrides_routing(self):
        with tempfile.TemporaryDirectory() as temporary:
            client = Path(temporary) / "mysql-arguments"
            client.write_text('#!/bin/sh\nprintf "%s\\n" "$@"\n')
            client.chmod(0o700)
            environment = dict(os.environ, DURIS_REAL_MYSQL_CLIENT=str(client),
                               DB_SOCKET="/tmp/synthetic-restore.sock")
            for defaults in ([], ["--no-defaults"]):
                with self.subTest(defaults=defaults):
                    result = subprocess.run([
                        "bash", str(ROOT / "scripts/mysql_socket_bin/mysql"),
                        *defaults, "-h", "ignored-host", "-P3307", "--protocol=tcp",
                        "--socket=/tmp/ignored.sock", "--user=restore", "-N", "-B",
                        "duris_restore", "-e", "SELECT 1",
                    ], env=environment, capture_output=True, text=True, check=True)
                    self.assertEqual(result.stdout.splitlines(), [
                        *defaults, "--protocol=socket", "--socket=/tmp/synthetic-restore.sock",
                        "--user=restore", "-N", "-B", "duris_restore", "-e", "SELECT 1",
                    ])

    def test_local_unix_socket_is_explicit_and_reaches_sealed_verifiers(self):
        manifest = runner.load_manifest()
        environment = {
            "ENVIRONMENT": "local", "DB_HOST": "127.0.0.1",
            "DB_NAME": "duris_dev", "DB_USER": "duris", "DB_PASSWD": "secret",
            "DB_SOCKET": "/run/mysqld/mysqld.sock",
        }
        with mock.patch.dict(os.environ, environment, clear=True):
            executor = runner.MysqlExecutor(manifest)
            self.assertIn("--protocol=socket", executor.command)
            self.assertIn("--socket=/run/mysqld/mysqld.sock", executor.command)
            with mock.patch.object(runner.shutil, "which", return_value="/usr/bin/mysql"), \
                    mock.patch.object(runner.subprocess, "run") as process:
                process.return_value.returncode = 0
                # The server's version, which the runner asks for before a verifier.
                process.return_value.stdout = b"10.11.14-MariaDB\n"
                executor.verify(manifest.migrations[0])
                verify_environment = process.call_args.kwargs["env"]
                self.assertEqual(verify_environment["DURIS_REAL_MYSQL_CLIENT"],
                                 "/usr/bin/mysql")
                self.assertTrue(verify_environment["PATH"].startswith(
                    str(ROOT / "scripts/mysql_socket_bin") + os.pathsep))

        environment["DB_SOCKET"] = "relative/socket"
        with mock.patch.dict(os.environ, environment, clear=True):
            with self.assertRaisesRegex(runner.MigrationContractError, "absolute"):
                runner.MysqlExecutor(manifest)

    def test_legacy_data_markers_are_not_recast_as_complete_history(self):
        ledger = (ROOT / "migrations/immutable_migration_ledger.sql").read_text()
        legacy = (ROOT / "migrations/run_migration.sh").read_text()
        self.assertIn("mud_schema_baselines", ledger)
        self.assertIn("mud_schema_history", ledger)
        self.assertIn("mud_schema_migration_state", ledger)
        self.assertNotIn("DROP TABLE mud_schema_migrations", ledger)
        adoption = (ROOT / "migrations/adopt_migration_baseline.sh").read_text()
        self.assertIn("verified_legacy_adoption", adoption)
        self.assertIn("migration_runner.py\" run", adoption)
        self.assertIn("verify_runtime_compatibility.sh", adoption)
        self.assertIn("TOTAL=147", legacy)


if __name__ == "__main__":
    unittest.main()
