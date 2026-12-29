/*
FILE : BackgroundTransfer.h
PROJECT : Omni360
DESCRIPTION : downloads through the background downloader in the Guide plugin
              (BackgroundDownload/), so that they carry on while a game runs
              and the Guide lists them in Active Downloads. The queues use it
              when the plugin is loaded, and their own connections when not.
*/

#ifndef BACKGROUND_TRANSFER_H
#define BACKGROUND_TRANSFER_H

#include <string>
#include <xtl.h>
#include "../BackgroundDownload/include/background_download.h"
#include "downloadFile.h" // DownloadProgressFn, HTTP_STATUS_CANCELLED

// What the functions below return besides an HTTP status. 200 is success and
// -1 a failure without a status.
#define BACKGROUND_STOPPED     HTTP_STATUS_CANCELLED
#define BACKGROUND_REMOVED     (-20) // by the user, in the Guide
#define BACKGROUND_UNAVAILABLE (-21) // nothing was started: download it another way

enum BackgroundStop
{
    BACKGROUND_CONTINUE,
    BACKGROUND_LEAVE,  // the app closes, and the download carries on
    BACKGROUND_PAUSE,
    BACKGROUND_REMOVE
};

// The queue's job that files are downloaded for.
class BackgroundJob
{
public:
    virtual const char *Name() = 0; // the Guide shows files with the same one as one download
    virtual BackgroundStop Stop() = 0;
    virtual void Removed() = 0; // the user removed the download in the Guide

    // total is 0 while it isn't known. BackgroundDownloadFile reports to its
    // DownloadProgressFn instead.
    virtual void Progress(unsigned long long /*done*/, unsigned long long /*total*/, unsigned long long /*bytesPerSec*/) {}

    // From BackgroundDownloadFile: what BackgroundForget needs if the job is
    // cancelled later, or "" for nothing.
    virtual void NoteFile(const char * /*path*/) {}

protected:
    ~BackgroundJob() {}
};

struct BackgroundFile
{
    std::string url;
    std::string headers; // each line ending in "\r\n"; empty for none
    std::string path;    // on Hdd1: or a USB drive. It exists only once it's whole.
    bool hasRange;
    BGDL_RANGE range;    // valid if hasRange
};

bool BackgroundAvailable();

// Waits until every file is there. Files and downloads that an earlier run
// left are picked up by their paths.
int BackgroundFetch(const BackgroundFile *files, int count, BackgroundJob *job);

// Removes the downloads to this path and to anything in the folder of that name.
void BackgroundForget(const char *path);

// The job whose files this thread downloads. BackgroundDownloadFile does
// nothing without one.
void BackgroundSetJob(BackgroundJob *job); // kept, not copied; NULL for none

// Downloads one file, or a range of it, for the thread's job. The PC helper
// goes first where it would take the download, unless this one has begun.
// progressTotal is what progress counts towards if the file isn't all there is
// to do, and 0 otherwise.
int BackgroundDownloadFile(const std::string &url, const char *headers, const BGDL_RANGE *range,
                           const std::string &path, unsigned long long progressTotal, DownloadProgressFn progress);

// What BackgroundDownloadFile has on the drive for this, from an earlier start.
// It is part of the space the file needs.
unsigned long long BackgroundBytes(const std::string &url, const BGDL_RANGE *range, const std::string &path);

// False if BackgroundDownloadFile would return BACKGROUND_UNAVAILABLE at once.
bool BackgroundTakes(const std::string &url, const BGDL_RANGE *range, const std::string &path);

#endif
