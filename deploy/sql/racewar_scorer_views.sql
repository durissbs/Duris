-- Install in the Duris database as a durable administrative definer, not
-- the scorer. No grants on raw critical receipts or raw telemetry are needed.
-- These read-only projections are an operator-managed access boundary.
CREATE OR REPLACE SQL SECURITY DEFINER VIEW racewar_stone_receipt AS
SELECT o.operation_id, o.zone_number, o.group_size, o.created_at,
       COALESCE(OCTET_LENGTH(i.result_payload),0) AS receipt_size,
       COALESCE(HEX(SUBSTRING(i.result_payload,1,4)),'') AS receipt_header,
       COALESCE(HEX(SUBSTRING(i.result_payload,43+4*o.group_size,9)),'') AS receipt_metadata,
       IF(i.payload_version=4,3,ORD(SUBSTRING(i.result_payload,43+4*o.group_size,1))) AS receipt_flags,
       p.participant_index, p.pid, p.racewar, p.level,
       CAST(CONV(HEX(REVERSE(SUBSTRING(i.result_payload,
           23+4*p.participant_index,4))),16,10) AS UNSIGNED) AS receipt_pid,
       CAST(CONV(HEX(REVERSE(SUBSTRING(i.result_payload,
           IF(i.payload_version=4,43+4*o.group_size+25*p.participant_index,
           52+4*o.group_size+p.participant_index*
           (IF((ORD(SUBSTRING(i.result_payload,43+4*o.group_size,1)) & 1)<>0,25,9)
           +IF(i.payload_version=6,4,0))),4))),16,10) AS UNSIGNED) AS receipt_amount,
       i.payload_version AS receipt_version,
       CAST(CONV(HEX(REVERSE(SUBSTRING(i.result_payload,5,4))),16,10) AS UNSIGNED) AS receipt_zone,
       CAST(CONV(HEX(REVERSE(SUBSTRING(i.result_payload,21,2))),16,10) AS UNSIGNED) AS receipt_group,
       p.assist_bonus,
       IF(i.payload_version=6,CAST(CONV(HEX(REVERSE(SUBSTRING(i.result_payload,
           77+4*o.group_size+29*p.participant_index,4))),16,10) AS UNSIGNED),0) AS receipt_bonus
FROM zone_touch_outcome o
LEFT JOIN critical_operation_inbox i ON i.operation_id=o.operation_id
    AND i.command_type=12 AND i.status=1 AND i.result_code=0 AND i.payload_version IN (4,5,6)
LEFT JOIN zone_touch_outcome_participant p ON p.operation_id=o.operation_id;

CREATE OR REPLACE SQL SECURITY DEFINER VIEW racewar_divine_receipt AS
SELECT committed_at,
       CAST(CONV(HEX(REVERSE(SUBSTRING(result_payload,33,8))),16,10) AS UNSIGNED) AS amount_copper
FROM critical_operation_inbox
WHERE command_type=19 AND status=1 AND result_code=0 AND OCTET_LENGTH(result_payload)=48
  AND HEX(SUBSTRING(result_payload,37,4))='00000000'
  AND HEX(SUBSTRING(result_payload,33,4))<>'00000000';

CREATE OR REPLACE SQL SECURITY DEFINER VIEW racewar_telemetry_progression AS
SELECT environment_id, season_id, occurrence_utc_usec,
       progression_observation_status, progression_applied_xp
FROM telemetry_interval
WHERE record_kind=6 AND progression_kind=1 AND progression_source NOT IN (4,6)
  AND progression_before_level BETWEEN 1 AND 56;

CREATE OR REPLACE SQL SECURITY DEFINER VIEW racewar_telemetry_gap AS
SELECT environment_id, season_id, start_utc_usec, end_utc_usec, dropped_records
FROM telemetry_interval WHERE record_kind=4;
