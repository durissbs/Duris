#!/usr/bin/env bash
# Score racewar balance on a disposable, fully migrated schema.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT/tests/async/disposable_schema.sh"
"${disposable_mysql[@]}" "$DB_NAME" < "$ROOT/deploy/sql/racewar_scorer_views.sql"
python3 "$ROOT/tests/async/test_racewar_score_job.py" --mysql
