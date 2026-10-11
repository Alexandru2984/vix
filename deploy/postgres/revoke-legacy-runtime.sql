\set ON_ERROR_STOP on

BEGIN;

REVOKE ALL ON DATABASE :"database_name" FROM :"legacy_role";
REVOKE ALL ON SCHEMA public FROM :"legacy_role";
REVOKE ALL ON ALL TABLES IN SCHEMA public FROM :"legacy_role";
REVOKE ALL ON ALL SEQUENCES IN SCHEMA public FROM :"legacy_role";
REVOKE ALL ON ALL FUNCTIONS IN SCHEMA public FROM :"legacy_role";

COMMIT;
