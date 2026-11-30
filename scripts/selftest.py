"""Run the AURA 20-agent selftest show. Equivalent to: python -m aura selftest"""

import sys

from aura.selftest import run

if __name__ == "__main__":
    sys.exit(run())
