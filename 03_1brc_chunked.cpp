#include <stdio.h>
#include <sys/mman.h>
#include <atomic>
#include <string.h>
#include <memory.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>

#include "1brc_utils.hpp"
#include "stringzilla/hash.h"

const constexpr u32 MAX_STATION_NAME_LEN = 32;
const constexpr u32 MAX_LINE_LEN = 32;
const constexpr u32 MAX_STATION_NUM = 10000;
const constexpr u32 HASH_TABLE_LEN = 64 * 1024;
static_assert(HASH_TABLE_LEN == 0x10000, "we currently use uint16 overflow to calc the hash, so length must be this");

struct HashesArray
{
    u32 curIdx = 0;
    u16 data[MAX_STATION_NUM];
};

struct StationData
{
    // TODO: could try changing these to u32s
    u32 occurrences;
    s32 total;
    s16 max = -1000;
    s16 min = 1000;
};

struct Stations
{
    alignas(32) char names[HASH_TABLE_LEN][MAX_STATION_NAME_LEN];
    alignas(16) StationData data[HASH_TABLE_LEN];
    u32 stationCount;
};

struct Context1BRC
{
    std::atomic<u32> taskIdx = 0;
    u32 taskNum;
    u32 chunkSize;
    u8** taskPosArray;
    HashesArray hashes;

    Context1BRC(u8* buf, u64 size, u64 chunkSize) :
        chunkSize(chunkSize)
    {
        InitialiseTasks(buf, size, chunkSize);
    }

    void InitialiseTasks(u8* buf, u64 size, u64 chunkSize)
    {
        taskNum = size/chunkSize + 1;
        taskPosArray = (u8**)malloc(sizeof(u8*)*(taskNum+1));

        taskPosArray[0] = buf;
        for (u32 i = 1; i < taskNum; i++)
        {
            taskPosArray[i] = buf + chunkSize * i;
            taskPosArray[i] = (u8*)memchr(taskPosArray[i], '\n', 32) + 1;
        }

        taskPosArray[taskNum] = buf + size;
    }


    ~Context1BRC()
    {
        if (taskPosArray)
        {
            free(taskPosArray);
        }
    }
};

struct ThreadParams
{
    u32 threadIdx;
    Context1BRC* context;
    Stations* stations;
};

template <u32 NUM_STREAMS>
struct StdLibParser
{
    alignas(64) u8* curPos[NUM_STREAMS];
    u64 nameLen[NUM_STREAMS];
    u8* nameStart[NUM_STREAMS];
    u8* endPos[NUM_STREAMS];
    alignas(64) s16 temps[NUM_STREAMS];
    u16 hashes[NUM_STREAMS];

    void inline Initialise(u8* buf, u64 size)
    {
        u64 blockSize = size / NUM_STREAMS;

        curPos[0] = buf;
        for (u32 i = 1; i < NUM_STREAMS; i++)
        {
            u8* target = buf + blockSize * i;
            curPos[i] = (u8*)memchr(target, '\n', MAX_LINE_LEN) + 1;
            endPos[i-1] = curPos[i];
        }

        endPos[NUM_STREAMS - 1] = buf + size;
    }

    bool inline ContinueStreaming()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            if (curPos[i] >= endPos[i])
            {
                return false;
            }
        }
        return true;
    }

    void GetNextLine()
    {
#if 0
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            // get the semicolon pos
            scPos[i] = (u8*)memchr(curPos[i], ';', 32);
        }

        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            nameLen[i] = scPos[i] - curPos[i] - 1;
        }
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            hashes[i] = sz_hash((char*)curPos[i], nameLen[i], 0);
        }
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            nameStart[i] = curPos[i];
            curPos[i] = scPos[i] + 1;
        }
#else
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            // get the semicolon pos
            u8* scPos = (u8*)memchr(curPos[i], ';', 32);
            nameLen[i] = scPos - curPos[i];
            hashes[i] = sz_hash((char*)curPos[i], nameLen[i], 0);
            nameStart[i] = curPos[i];
            curPos[i] = scPos + 1;
        }
#endif
    }

    // credit to Quan Anh Mai from 1brc's best java implementation
    // Special method to convert a number in the ascii number into an int without branches created by Quan Anh Mai.
    s32 ParseNumber(s32 decimalPointPos, s64 packedNum)
    {
        int shift = 28 - decimalPointPos;
        // neg is -1 if negative, 0 otherwise
        long neg = (~packedNum << 59) >> 63;
        long designMask = ~(neg & 0xFF);
        // Align the number to a specific position and transform the ascii to digit value
        long digits = ((packedNum & designMask) << shift) & 0x0F000F0F00L;
        // Now digits is in the form 0xUU00TTHH00 (UU: units digit, TT: tens digit, HH: hundreds digit)
        // 0xUU00TTHH00 * (100 * 0x1000000 + 10 * 0x10000 + 1) =
        // 0x000000UU00TTHH00 + 0x00UU00TTHH000000 * 10 + 0xUU00TTHH00000000 * 100
        long absValue = ((digits * 0x640a0001) >> 32) & 0x3FF;
        return (absValue ^ neg) - neg;
    }

    void inline ParseTemp()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            s64 packedNum = *(s64*)curPos[i];
            // also from Quan Anh Mai from 1brc's best java implementation
            // TODO: try understand why this works
            s32 decimalPointPos = __builtin_ctzl(~packedNum & 0x10101000UL);
            temps[i] = ParseNumber(decimalPointPos, packedNum);
            curPos[i] += (decimalPointPos >> 3) + 3;
        }
    }

    void inline UpdateData(Stations* stations)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            StationData& data = stations->data[hashes[i]];
            if (data.occurrences == 0)
            {
                strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
            }
            if (data.max < temps[i])
            {
                data.max = temps[i];
            }
            if (data.min > temps[i])
            {
                data.min = temps[i];
            }

            data.total += temps[i];
            data.occurrences += 1;
        }
    }

    void inline UpdateDataAndRecordHash(Stations* stations, HashesArray* recordedHashes)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            StationData& data = stations->data[hashes[i]];

            if (data.occurrences == 0)
            {
                strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
                recordedHashes->data[recordedHashes->curIdx++] = hashes[i];
            }
            if (data.max < temps[i])
            {
                data.max = temps[i];
            }
            if (data.min > temps[i])
            {
                data.min = temps[i];
            }

            data.total += temps[i];
            data.occurrences += 1;
        }
    }

    void GetNextLine(u32 i)
    {
        u8* scPos = (u8*)memchr(curPos[i], ';', 32);
        nameLen[i] = scPos - curPos[i];
        // TODO: i can probably do better than stringzilla's super fast hash if 
        // i just don't give a crap about hash quality and do a simple xor
        // (possibly using simd?)
        hashes[i] = sz_hash((char*)curPos[i], nameLen[i], 0);
        nameStart[i] = curPos[i];
        curPos[i] = scPos + 1;
    }
    void ParseTemp(u32 i)
    {
        s64 packedNum = *(s64*)curPos[i];
        // also stolen from 1brc's best java implementation
        // TODO: try understand why this works
        s32 decimalPointPos = __builtin_ctzl(~packedNum & 0x10101000UL);
        temps[i] = ParseNumber(decimalPointPos, packedNum);
        curPos[i] += (decimalPointPos >> 3) + 3;
    }

    void UpdateData(Stations* stations, u32 i)
    {
        StationData& data = stations->data[hashes[i]];
        if (data.occurrences == 0)
        {
            strncpy(stations->names[hashes[i]], (char*)nameStart[i], nameLen[i]);
        }
        if (data.max < temps[i])
        {
            data.max = temps[i];
        }
        if (data.min > temps[i])
        {
            data.min = temps[i];
        }

        data.total += temps[i];
        data.occurrences += 1;
    }

    void ProcessLeftOvers(Stations* stations)
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            while (curPos[i] < endPos[i])
            {
                GetNextLine(i);
                ParseTemp(i);
                UpdateData(stations, i);
            }
        }
    }


    void inline FakeUseTempAndHash()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            asm volatile ( "" : : "g"(&temps[i]) : "memory" );
            asm volatile ( "" : : "g"(&hashes[i]) : "memory" );
        }
    }

    void inline FakeOutput(Stations* stations)
    {
        for (u32 i = 0; i < HASH_TABLE_LEN; i++)
        {
            asm volatile ( "" : : "g"(&stations->data[i]) : "memory" );
            asm volatile ( "" : : "g"(&stations->names[i]) : "memory" );
        }
    }

    void inline FakeNameAndSC()
    {
        for (u32 i = 0; i < NUM_STREAMS; i++)
        {
            asm volatile ( "" : : "g"(&nameStart[i]) : "memory" );
            asm volatile ( "" : : "g"(&nameLen[i]) : "memory" );
        }
    }
};

void CollectAndParseData(u8* buf, u64 size, Stations* stations)
{
    const int NUM_STREAMS = 2;
    StdLibParser<NUM_STREAMS> parseState;
    parseState.Initialise(buf, size);
    while (parseState.ContinueStreaming())
    {
        parseState.GetNextLine();
        parseState.ParseTemp();
        parseState.UpdateData(stations);
    }
    parseState.ProcessLeftOvers(stations);
}

void CollectAndParseDataAndRecordHashes(u8* buf, u64 size, Stations* stations, HashesArray* hashes)
{
    const int NUM_STREAMS = 2;
    StdLibParser<NUM_STREAMS> parseState;
    parseState.Initialise(buf, size);
    while (parseState.ContinueStreaming())
    {
        parseState.GetNextLine();
        parseState.ParseTemp();
        parseState.UpdateDataAndRecordHash(stations, hashes);
    }
    parseState.ProcessLeftOvers(stations);
}

void *ThreadEntryJobPool(void* arg)
{
    ThreadParams* params = (ThreadParams*)arg;

    u8** taskArr = params->context->taskPosArray;

    while (true)
    {
        u32 taskSize = params->context->chunkSize;
        size_t taskIdx = params->context->taskIdx.fetch_add(1, std::memory_order_relaxed);
        if (taskIdx >= params->context->taskNum)
        {
            break;
        }
        taskSize = taskArr[taskIdx+1] - taskArr[taskIdx];

        if (params->threadIdx == 0)
        {
            CollectAndParseDataAndRecordHashes(taskArr[taskIdx], taskSize,
                params->stations, &params->context->hashes);
        }
        else
        {
            CollectAndParseData(taskArr[taskIdx], taskSize, params->stations);
        }
    }
    return nullptr;
}

void PrintStationData(const Stations& stations, HashesArray hashes)
{
    FILE* file = fopen("station_data.txt", "w");
    if (!file)
    {
        fprintf(stderr, "failed to open station data file for writing\n");
    }
    fprintf(stdout, "{");
    for (u32 i = 0; i < hashes.curIdx; i++)
    {
        u16 hash = hashes.data[i];
        if (stations.data[hash].occurrences == 0)
        {
            fprintf(stderr, "station with no occurrences in hashes array\n");
            continue;
        }

        float min = (float)stations.data[hash].min / 10.0f;
        float max = (float)stations.data[hash].max / 10.0f;

        float avg = (float)stations.data[hash].total / ((float)stations.data[hash].occurrences * 10.0f);

        if (i < hashes.curIdx - 1)
        {
            fprintf(stdout, "%s=%.1f/%.1f/%.1f, ", stations.names[hash], min, avg, max);
        }
        else
        {
            fprintf(stdout, "%s=%.1f/%.1f/%.1f", stations.names[hash], min, avg, max);
        }
    }
    fprintf(stdout, "}\n");
    fclose(file);
}

int CompareStationNames(const void* h1, const void* h2, void* arg)
{
    char (*names)[MAX_STATION_NAME_LEN] = (char (*)[MAX_STATION_NAME_LEN])arg;
    u16 hash1 = *(u16*)h1;
    u16 hash2 = *(u16*)h2;
    return strcmp(names[hash1], names[hash2]);
}

void MergeStations(Stations* stations, u32 numThreads, HashesArray hashes)
{
    Stations merged;
    for (u32 i = 0; i < hashes.curIdx; i++)
    {
        u16 hash = hashes.data[i];
        // this is completely fucked
        // the hash tables are not the same...
        if (stations[0].data[hash].occurrences == 0)
        {
            continue;
        }
        
        s16 max = stations[0].data[hash].max;
        s16 min = stations[0].data[hash].min;
        s32 total = stations[0].data[hash].total;
        u32 occurrences = stations[0].data[hash].occurrences;
        for (u32 threadIdx = 1; threadIdx < numThreads; threadIdx++)
        {
            max = max < stations[threadIdx].data[hash].max ? stations[threadIdx].data[hash].max : max;
            min = stations[threadIdx].data[hash].min < min ? stations[threadIdx].data[hash].min : min;
            total += stations[threadIdx].data[hash].total;
            occurrences += stations[threadIdx].data[hash].occurrences;
        }

        merged.data[hash].max = max;
        merged.data[hash].min = min;
        merged.data[hash].total = total;
        merged.data[hash].occurrences = occurrences;
        strncpy(merged.names[hash], stations[0].names[hash], MAX_STATION_NAME_LEN);
    }

    qsort_r(hashes.data, hashes.curIdx, sizeof(u16), CompareStationNames, merged.names);
    PrintStationData(merged, hashes);
}

std::atomic<bool> RUNNING = true;
void handle_child_signal(int sig) {
    RUNNING = false;
}

int main(int argc, char** argv)
{
    if (argc != 2 && argc != 3)
    {
        fprintf(stderr, "Usage: %s filename [num_threads]\n", argv[0]);
        return 1;
    }
    u32 numThreads = ParseNumThreads(argc, argv);
    if (numThreads == 0)
    {
        return 1;
    }
    signal(SIGUSR1, handle_child_signal);
    pid_t pid = fork();
    if (pid == 0)
    {
        int fd = open(argv[1], O_RDONLY);
        if (fd < 0)
        {
            fprintf(stderr, "open file failed\n");
            return 0;
        }

        u64 fileSize = GetFileSize(argv[1]);

        const u64 CHUNK_SIZE = 1024*1024*16; // 2 MB

        u8* buf = (u8*)mmap(NULL, fileSize, PROT_READ, MAP_PRIVATE, fd, 0);
        Context1BRC ctx(buf, fileSize, CHUNK_SIZE);

        ThreadParams params[MAX_THREADS];
        Stations* stationsAll = new Stations[numThreads]();
        
        pthread_t threads[MAX_THREADS];
        for (u32 i = 0; i < numThreads; i++)
        {
            params[i].threadIdx = i;
            params[i].context = &ctx;
            params[i].stations = &stationsAll[i];
            pthread_create(&threads[i], nullptr, ThreadEntryJobPool, &params[i]);
        }

        for (u32 i = 0; i < numThreads; i++)
        {
            pthread_join(threads[i], nullptr);
        }
        MergeStations(stationsAll, numThreads, ctx.hashes);
        delete[] stationsAll;
        munmap(buf, fileSize);
        close(fd);
        kill(getppid(), SIGUSR1);
    }
    else
    {
        while (RUNNING)
        {
            usleep(10000);
        }
    }
}
