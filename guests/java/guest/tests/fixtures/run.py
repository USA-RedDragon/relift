import os
import resource
import sys

if sys.platform != "darwin":
    limit = 1 << 30
    resource.setrlimit(resource.RLIMIT_AS, (limit, limit))
os.execv(sys.argv[1], sys.argv[1:])
