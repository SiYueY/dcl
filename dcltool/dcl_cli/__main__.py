"""Allow `python3 -m dcl_cli` invocation."""
import sys
from .main import main

if __name__ == "__main__":
    sys.exit(main())
