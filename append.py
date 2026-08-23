import time
from datetime import datetime

filename = "output.txt"

while True:
    with open(filename, "a") as f:
        f.write(f"{datetime.now().isoformat()} - New line\n")
    time.sleep(0.01)  # 10 ms
