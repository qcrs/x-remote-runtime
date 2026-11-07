The build now regenerates summary.json, family-plan.json, and partial-closure.json
from the authoritative ledger and validates coverage for every retained PARTIAL
row. The post-build independent server/client regression passes on port 50086.
