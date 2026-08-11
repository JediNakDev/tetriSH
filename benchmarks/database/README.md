# PipeRunner benchmark

`piperunner.c` records the private-child fire-and-forget path.
The driver varies producer threads, queue capacity, statement size, child service time, and child availability through `benchmark_piperunner_profile_t`.

Admission latency ends when the queue accepts or rejects a submission.
Execution completes later and is reported independently, so a queueing bottleneck cannot be mistaken for a slow child.
Shutdown records the occupancy and admission cutoff at stop, then the work completed or failed while draining.
