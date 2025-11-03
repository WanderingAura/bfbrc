#include <sys/stat.h>
#include <stdio.h>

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