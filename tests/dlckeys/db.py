"""A licence database as the console's, for test.c."""
import json, os, sqlite3, sys
if os.path.exists(sys.argv[1]): os.remove(sys.argv[1])
db = sqlite3.connect(sys.argv[1])
db.execute("PRAGMA page_size=4096")
db.execute("CREATE TABLE entitlement_1 (`Entitlement_id`\tTEXT NOT NULL,`JSON` TEXT,`Active_flag` BOOLEAN,`Package_type` TEXT)")
for label, kind, active, key, spaced, size in (
        ("REALKEY000000001", "PSAL", 1, True, False, 0), ("HIDDENKEY0000001", "PSAC", 1, True, True, 50000000),
        ("NOKEY00000000001", "PSAL", 1, False, False, 0), ("RETURNED00000001", "PSAL", 0, True, False, 0),
        ("SMALL00000000001", "PSAC", 1, True, True, 1179648), ("TOOLARGE00000001", "PSAC", 1, True, False, 0x170001)):
    data = {"entitlementAttributes": [{"entitlementKeyFlag": key, "platformId": "ps5", "packageFileSize": size}], "gameMeta": {"name": label}}
    db.execute("INSERT INTO entitlement_1 VALUES (?,?,?,?)", (f"UP0001-PPSA00001_00-{label}",
               json.dumps(data, separators=None if spaced else (",", ":")), active, kind))
db.commit()
