# System reference benchmark

`benchmark-system` measures production binaries with encrypted clients.
It runs the 1, 16, 64, 128, and 254-client one-room scenarios and, at 254 clients, the one-room, one-player-per-room, and fixed uneven twenty-room layouts.

The reference cadence is one command per client every 100 ms, or 2,540 offered commands per second at 254 clients, alongside pushed STATE traffic.
Warm-up traffic is excluded from the reported measurements.

The result configuration records every client's STATE frame count and longest silence, together with CPU, peak memory, descriptors, processes, threads, context switches, completion time, and shutdown duration.
The latency histogram is specifically the send-to-next-state latency.
