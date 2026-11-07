The compatibility closure remote phase now runs independently without requiring
pre-populated native probe files. It generates the native function expectation
and error enum table when absent, then validates independent CRX9 remote family,
function, expansion, control-alias, and protocol behavior.
