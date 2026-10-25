#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>

#include "1brc_utils.hpp"

u64 GetFileSize(const char* name)
{
    struct stat fileStat;
    int ret = stat(name, &fileStat);
    if (ret < 0)
    {
        fprintf(stderr, "Get file size failed\n");
    }
    return fileStat.st_size;
}

u32 ParseNumThreads(int argc, char** argv)
{
    if (argc < 3)
    {
        return DEFAULT_NUM_THREADS;
    }
    char* end;
    long numThreads = strtol(argv[2], &end, 10);
    if (*end != '\0' || numThreads < 1 || numThreads > MAX_THREADS)
    {
        fprintf(stderr, "number of threads must be between 1 and %d\n", MAX_THREADS);
        return 0;
    }
    return (u32)numThreads;
}
