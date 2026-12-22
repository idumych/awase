/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */


#include "LivePool.h"

#include "Thermal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>


namespace awase {


static const size_t kMaxEvents = 50;
static const size_t kHistoryBuckets = 24;
static const double kBucketSeconds = 300;
static const double kPackagesEvery = 60;
// Builds resume once the CPU is this much below the limit again, so they
// don't stop and start around it.
static const int kCoolBy = 5;


static bool
MakeDirectories(const std::string& path)
{
	std::string sofar;
	for (size_t i = 0; i <= path.size(); i++) {
		if (i == path.size() || path[i] == '/') {
			if (!sofar.empty() && mkdir(sofar.c_str(), 0755) != 0
				&& errno != EEXIST)
				return false;
		}
		if (i < path.size())
			sofar += path[i];
	}
	return true;
}


// HaikuPorter's target architecture for the coordinator's platform, when
// Awase runs on that platform (Renku or Haiku); NULL when it can't build for
// it itself.
static const char*
NativeArchitecture(const std::string& platform)
{
#if defined(__HAIKU__) && defined(__x86_64__)
	if (platform == "x86_64")
		return "x86_64";
#elif defined(__HAIKU__) && defined(__aarch64__)
	if (platform == "arm64")
		return "arm64";
#elif defined(__HAIKU__) && defined(__i386__)
	if (platform == "x86")
		return "x86_gcc2";
#else
	(void)platform;
#endif
	return NULL;
}


#if defined(__HAIKU__)
static const char*
ThisPlatform()
{
#if defined(__x86_64__)
	return "x86_64";
#elif defined(__aarch64__)
	return "arm64";
#elif defined(__i386__)
	return "x86";
#else
	return "this";
#endif
}
#endif


static std::vector<std::string>
PackagesIn(const std::string& directory)
{
	std::vector<std::string> found;
	DIR* dir = opendir(directory.c_str());
	if (dir == NULL)
		return found;
	struct dirent* entry;
	while ((entry = readdir(dir)) != NULL) {
		std::string name = entry->d_name;
		if (name.size() > 5 && name.compare(name.size() - 5, 5, ".hpkg") == 0)
			found.push_back(directory + "/" + name);
	}
	closedir(dir);
	std::sort(found.begin(), found.end());
	return found;
}


static void
EmptyDirectory(const std::string& directory)
{
	std::vector<std::string> files;
	DIR* dir = opendir(directory.c_str());
	if (dir == NULL)
		return;
	struct dirent* entry;
	while ((entry = readdir(dir)) != NULL) {
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			files.push_back(directory + "/" + entry->d_name);
	}
	closedir(dir);
	for (size_t i = 0; i < files.size(); i++)
		unlink(files[i].c_str());
	rmdir(directory.c_str());
}


LivePool::LivePool()
	:
	fQuit(false),
	fIdle(true),
	fStart(0),
	fBucketStart(0),
	fTemperature(CpuTemperature),
	fHeatEvery(5),
	fNextHeatCheck(0)
{
	fLimits.cores = 1;
	fLimits.maxCores = 1;
	fLimits.idleOnly = false;
	fLimits.maxTemperature = 85;
	fLimits.paused = false;

	fState.state = kLiveOff;
	fState.hasJob = false;
	fState.phase = kFetching;
	fState.elapsed = 0;
	fState.uploaded = 0;
	fState.toUpload = 0;
	fState.builds = 0;
	fState.succeeded = 0;
	fState.failed = 0;
	fState.buildSeconds = 0;
	fState.history.push_back(0);
	fState.now = 0;
	fState.nextPoll = 0;
	fState.temperature = -1;
	fState.tooHot = false;
	fStart = _Now();
}


LivePool::~LivePool()
{
	Stop();
}


double
LivePool::_Now() const
{
	using namespace std::chrono;
	return duration_cast<duration<double> >(
		steady_clock::now().time_since_epoch()).count();
}


void
LivePool::Start(const LiveConfig& config)
{
	Stop();
	std::lock_guard<std::mutex> lock(fLock);
	fConfig = config;
	if (fConfig.pollSeconds < 5)
		fConfig.pollSeconds = 5;
	fQuit = false;
	fState.server = config.server;
	fState.state = kLiveConnecting;
	fState.message = "Connecting to " + config.server;
	fThread = std::thread(&LivePool::_Run, this);
}


void
LivePool::Stop()
{
	{
		std::lock_guard<std::mutex> lock(fLock);
		fQuit = true;
	}
	fWake.notify_all();
	if (fThread.joinable())
		fThread.join();
	std::lock_guard<std::mutex> lock(fLock);
	fState.state = kLiveOff;
	fState.message = "Not connected";
	fState.hasJob = false;
}


void
LivePool::SetLimits(const Limits& limits)
{
	{
		std::lock_guard<std::mutex> lock(fLock);
		fLimits = limits;
		fNextHeatCheck = 0;		// judge the new limit at once
	}
	fWake.notify_all();
}


void
LivePool::SetIdle(bool idle)
{
	std::lock_guard<std::mutex> lock(fLock);
	fIdle = idle;
}


void
LivePool::SetTemperatureSource(std::function<int()> source,
	double everySeconds)
{
	std::lock_guard<std::mutex> lock(fLock);
	fTemperature = source;
	fHeatEvery = everySeconds;
	fNextHeatCheck = 0;
}


void
LivePool::SetTotals(int builds, int succeeded, int failed, double buildSeconds)
{
	std::lock_guard<std::mutex> lock(fLock);
	fState.builds = builds;
	fState.succeeded = succeeded;
	fState.failed = failed;
	fState.buildSeconds = buildSeconds;
}


LiveSnapshot
LivePool::Snapshot()
{
	std::lock_guard<std::mutex> lock(fLock);
	LiveSnapshot copy = fState;
	copy.now = _Now() - fStart;
	return copy;
}


bool
LivePool::_Wait(double seconds)
{
	std::unique_lock<std::mutex> lock(fLock);
	fWake.wait_for(lock, std::chrono::duration<double>(seconds),
		[this] { return fQuit; });
	return !fQuit;
}


void
LivePool::_Event(LiveEventKind kind, const std::string& text)
{
	std::lock_guard<std::mutex> lock(fLock);
	LiveEvent event;
	event.time = _Now() - fStart;
	event.kind = kind;
	event.text = text;
	fState.events.push_back(event);
	if (fState.events.size() > kMaxEvents)
		fState.events.erase(fState.events.begin());
}


void
LivePool::_SetState(LiveState state, const std::string& message)
{
	std::lock_guard<std::mutex> lock(fLock);
	fState.state = state;
	fState.message = message;
}


void
LivePool::_CheckHeat()
{
	std::function<int()> source;
	{
		std::lock_guard<std::mutex> lock(fLock);
		if (_Now() < fNextHeatCheck)
			return;
		fNextHeatCheck = _Now() + fHeatEvery;
		source = fTemperature;
	}
	// Outside the lock: a sensor can be slow to answer.
	int celsius = source ? source() : -1;

	bool started = false, ended = false;
	int limit;
	{
		std::lock_guard<std::mutex> lock(fLock);
		limit = fLimits.maxTemperature;
		fState.temperature = celsius;
		if (!fState.tooHot && celsius >= 0 && celsius > limit)
			started = fState.tooHot = true;
		else if (fState.tooHot && (celsius < 0 || celsius <= limit - kCoolBy)) {
			fState.tooHot = false;
			ended = true;
		}
	}
	char text[96];
	if (started) {
		snprintf(text, sizeof(text), "The CPU is at %d \xc2\xb0""C, over the "
			"%d \xc2\xb0""C limit: pausing", celsius, limit);
		_Event(kLiveInfo, text);
	} else if (ended) {
		if (celsius < 0)
			snprintf(text, sizeof(text), "The temperature sensor stopped "
				"answering: carrying on");
		else
			snprintf(text, sizeof(text), "The CPU has cooled to %d \xc2\xb0""C: "
				"carrying on", celsius);
		_Event(kLiveInfo, text);
	}
}


std::string
LivePool::_Holdup(LiveState& state)
{
	_CheckHeat();
	std::lock_guard<std::mutex> lock(fLock);
	state = kLivePaused;
	if (fLimits.paused)
		return "Paused";
	if (fState.tooHot) {
		char text[96];
		if (fState.temperature > fLimits.maxTemperature)
			snprintf(text, sizeof(text), "Too hot: the CPU is at %d \xc2\xb0""C, "
				"over your %d \xc2\xb0""C limit", fState.temperature,
				fLimits.maxTemperature);
		else {
			// Builds wait until the CPU is kCoolBy under the limit
			snprintf(text, sizeof(text), "Cooling down: the CPU is at %d "
				"\xc2\xb0""C, carrying on at %d \xc2\xb0""C", fState.temperature,
				fLimits.maxTemperature - kCoolBy);
		}
		return text;
	}
	if (fLimits.idleOnly && !fIdle) {
		state = kLiveWaitingIdle;
		return "Waiting for the computer to be idle";
	}
	return "";
}


std::string
LivePool::_DiskHoldup()
{
	if (fConfig.minFreeBytes <= 0)
		return "";
	// the work folder, or the nearest folder above it that exists
	std::string dir = fConfig.workDir;
	struct statvfs vfs;
	while (statvfs(dir.c_str(), &vfs) != 0) {
		size_t slash = dir.rfind('/');
		if (slash == std::string::npos || slash == 0)
			return "";
		dir.erase(slash);
	}
	int64_t free = (int64_t)vfs.f_bavail * vfs.f_frsize;
	if (free >= fConfig.minFreeBytes)
		return "";
	char text[160];
	snprintf(text, sizeof(text), "Waiting for disk space: %.1f GB free in %s, "
		"%lld GB needed", free / 1073741824.0, fConfig.workDir.c_str(),
		(long long)(fConfig.minFreeBytes >> 30));
	return text;
}


bool
LivePool::_UseHaikuPorter(std::string& why)
{
	const char* arch = NativeArchitecture(fPortal.Platform());
	if (arch == NULL) {
#if defined(__HAIKU__)
		why = "This build client is for " + fPortal.Platform()
			+ " but this is a " + ThisPlatform() + " machine: use a "
			+ ThisPlatform() + " client, or give a build command";
#else
		why = "No build command: Awase builds ports with HaikuPorter "
			"itself only on Renku and Haiku";
#endif
		return false;
	}
	fHaikuPorterDir = fConfig.workDir + "/haikuporter";
	std::string script = fHaikuPorterDir + "/build.sh";
	FILE* file = MakeDirectories(fHaikuPorterDir)
		? fopen(script.c_str(), "w") : NULL;
	if (file == NULL || fputs(HaikuPorterBuildScript(), file) < 0
			|| fclose(file) != 0) {
		why = "Can't write " + script;
		fHaikuPorterDir.clear();
		return false;
	}
	chmod(script.c_str(), 0755);
	fConfig.buildCommand = script;
	fHaikuPorterArch = arch;
	return true;
}


void
LivePool::_AddBuildTime(double seconds)
{
	std::lock_guard<std::mutex> lock(fLock);
	double now = _Now();
	if (fBucketStart == 0)
		fBucketStart = now;
	while (now - fBucketStart >= kBucketSeconds) {
		fBucketStart += kBucketSeconds;
		fState.history.push_back(0);
		if (fState.history.size() > kHistoryBuckets)
			fState.history.erase(fState.history.begin());
	}
	fState.history.back() += seconds;
	fState.buildSeconds += seconds;
}


void
LivePool::_Run()
{
	double backoff = 10;
	double nextPoll = 0;
	double nextPackages = 0;
	bool connected = false;

	while (true) {
		{
			std::lock_guard<std::mutex> lock(fLock);
			if (fQuit)
				return;
		}

		if (!connected) {
			_SetState(kLiveConnecting, "Connecting to " + fConfig.server);
			fPortal.Configure(fConfig.server, fConfig.clientId, fConfig.secret);
			PortalStatus status = fPortal.Authenticate();
			std::string why;
			if (status == kPortalOk && (!fConfig.buildCommand.empty()
					|| _UseHaikuPorter(why))) {
				connected = true;
				backoff = 10;
				{
					std::lock_guard<std::mutex> lock(fLock);
					fState.platform = fPortal.Platform();
				}
				_Event(kLiveInfo, "Connected to " + fConfig.server
					+ " as a " + fPortal.Platform() + " build client");
				// Older coordinators have no /me; the build command then
				// uses its own ports tree.
				int64_t leftOver = 0;
				if (fPortal.PortsRepo(fPortsUrl, fPortsBranch, &leftOver)
						== kPortalOk && !fPortsUrl.empty())
					_Event(kLiveInfo, "Ports tree: " + fPortsUrl + " ("
						+ fPortsBranch + ")");
				// Nothing is building while we connect: a job the coordinator
				// still has us on was left by a run that ended without giving
				// it back (a crash, a power cut). Give it back now rather
				// than leave it stuck until its lease runs out.
				if (leftOver != 0) {
					char text[96];
					snprintf(text, sizeof(text),
						"Gave back job %lld, left over from before",
						(long long)leftOver);
					// The coordinator answers 204, which the client calls
					// kPortalNoWork
					PortalStatus released = fPortal.Release(leftOver,
						"client stopped", "Awase stopped without giving this "
						"job back (a crash or a power cut) and was restarted.");
					if (released == kPortalOk || released == kPortalNoWork)
						_Event(kLiveInfo, text);
				}
			} else {
				if (status == kPortalUnauthorized)
					why = "The coordinator didn't accept this client's id and "
						"secret";
				else if (status != kPortalOk)
					why = "Can't reach the coordinator: " + fPortal.LastError();
				_SetState(kLiveError, why);
				_Event(kLiveProblem, why);
				// Neither a refused secret nor a machine that can't build
				// for the client mends itself soon
				if (!_Wait(status == kPortalUnauthorized
						|| status == kPortalOk ? 300 : backoff))
					return;
				backoff = std::min(backoff * 2, 300.0);
				continue;
			}
		}

		double now = _Now();
		if (now >= nextPackages) {
			std::vector<PortalPackage> packages;
			if (fPortal.RecentPackages(fPortal.Platform(), packages)
					== kPortalOk) {
				std::reverse(packages.begin(), packages.end());
				std::lock_guard<std::mutex> lock(fLock);
				fState.recent = packages;
			}
			nextPackages = now + kPackagesEvery;
		}

		LiveState holdState;
		std::string holdup = _Holdup(holdState);
		if (!holdup.empty()) {
			_SetState(holdState, holdup);
			if (!_Wait(1))
				return;
			continue;
		}
		std::string disk = _DiskHoldup();
		if (!disk.empty()) {
			_SetState(kLiveWaitingDisk, disk);
			if (!_Wait(5))
				return;
			continue;
		}

		if (now < nextPoll) {
			{
				std::lock_guard<std::mutex> lock(fLock);
				fState.state = kLiveIdle;
				fState.nextPoll = nextPoll - now;
			}
			if (!_Wait(std::min(1.0, nextPoll - now)))
				return;
			continue;
		}

		PortalJob job;
		PortalStatus status = fPortal.Next(job);
		if (status == kPortalNoWork) {
			_SetState(kLiveIdle, "No queued jobs for " + fPortal.Platform());
			nextPoll = _Now() + fConfig.pollSeconds;
			continue;
		}
		if (status != kPortalOk) {
			std::string why = "Asking for work failed: " + fPortal.LastError();
			_SetState(kLiveError, why);
			_Event(kLiveProblem, why);
			if (status == kPortalUnauthorized || status == kPortalNetworkError)
				connected = false;
			if (!_Wait(backoff))
				return;
			backoff = std::min(backoff * 2, 300.0);
			continue;
		}
		if (!_Build(job)) {
			// Given back: claiming again at once would take the same job.
			if (!_Wait(backoff))
				return;
			backoff = std::min(backoff * 2, 300.0);
			continue;
		}
		backoff = 10;
		nextPoll = 0;		// ask for the next job at once
		nextPackages = 0;	// and show what was just published
	}
}


bool
LivePool::_Build(const PortalJob& job)
{
	char name[48];
	snprintf(name, sizeof(name), "job-%lld", (long long)job.id);
	std::string jobDir = fConfig.workDir + "/" + name;
	std::string outDir = jobDir + "/out";
	EmptyDirectory(outDir);
	if (!MakeDirectories(outDir)) {
		fPortal.Release(job.id, "can't create " + outDir, "");
		_Event(kLiveProblem, job.port + ": can't create the work folder, "
			"gave the job back");
		_SetState(kLiveError, "Can't create " + outDir);
		return false;
	}

	int cores;
	{
		std::lock_guard<std::mutex> lock(fLock);
		cores = fLimits.cores;
		fState.hasJob = true;
		fState.job = job;
		fState.phase = kFetching;
		fState.elapsed = 0;
		fState.lastLine.clear();
		fState.uploaded = 0;
		fState.toUpload = 0;
	}
	char coresText[16], idText[32];
	snprintf(coresText, sizeof(coresText), "%d", cores);
	snprintf(idText, sizeof(idText), "%lld", (long long)job.id);

	std::vector<std::string> args;
	args.push_back(job.port);
	args.push_back(job.version);
	args.push_back(outDir);
	std::vector<std::pair<std::string, std::string> > environment;
	environment.push_back(std::make_pair("RENKUPORTS_PLATFORM", job.platform));
	environment.push_back(std::make_pair("RENKUPORTS_JOB_ID",
		std::string(idText)));
	environment.push_back(std::make_pair("RENKUPORTS_RECIPE_PATH",
		job.recipePath));
	environment.push_back(std::make_pair("AWASE_CORES",
		std::string(coresText)));
	// The portal's container clients pass these; a build command can
	// update its ports tree from them.
	if (!fPortsUrl.empty()) {
		environment.push_back(std::make_pair("RENKUPORTS_PORTS_URL",
			fPortsUrl));
		environment.push_back(std::make_pair("RENKUPORTS_PORTS_REF",
			fPortsBranch.empty() ? std::string("main") : fPortsBranch));
	}

	if (!fHaikuPorterDir.empty()) {
		environment.push_back(std::make_pair("AWASE_DIR", fHaikuPorterDir));
		environment.push_back(std::make_pair("AWASE_CONF",
			fHaikuPorterDir + "/haikuports.conf"));
		environment.push_back(std::make_pair("AWASE_ARCH", fHaikuPorterArch));
	}

	Builder builder;
	if (!builder.Start(fConfig.buildCommand, args, environment,
			jobDir + "/build.log")) {
		fPortal.Release(job.id, "can't start the build command "
			+ fConfig.buildCommand, "");
		_Event(kLiveProblem, job.port + ": can't start the build command, "
			"gave the job back");
		_SetState(kLiveError, "Can't start " + fConfig.buildCommand);
		std::lock_guard<std::mutex> lock(fLock);
		fState.hasJob = false;
		return false;
	}
	_SetState(kLiveBuilding, "Building " + job.port + " " + job.version);
	char buildText[32] = "";
	if (job.build > 1)
		snprintf(buildText, sizeof(buildText), " (build %d)", job.build);
	_Event(kLiveStarted, "Started " + job.port + " " + job.version
		+ buildText);

	double last = _Now();
	while (builder.Poll()) {
		bool quit;
		{
			std::lock_guard<std::mutex> lock(fLock);
			quit = fQuit;
		}
		if (quit) {
			builder.Stop();
			fPortal.Release(job.id, "client stopped", builder.Log());
			_Event(kLiveInfo, job.port + ": stopped with the client, "
				"gave the job back");
			EmptyDirectory(outDir);
			std::lock_guard<std::mutex> lock(fLock);
			fState.hasJob = false;
			return true;
		}

		LiveState holdState;
		std::string holdup = _Holdup(holdState);
		bool allowed = holdup.empty();
		if (!allowed && !builder.Paused()) {
			builder.Pause();
			_SetState(holdState, holdup == "Paused" ? "Build paused" : holdup);
		} else if (!allowed) {
			// Already paused; the reason may have changed (or the reading).
			_SetState(holdState, holdup == "Paused" ? "Build paused" : holdup);
		} else if (allowed && builder.Paused()) {
			builder.Resume();
			_SetState(kLiveBuilding, "Building " + job.port + " "
				+ job.version);
		}

		double now = _Now();
		if (!builder.Paused())
			_AddBuildTime(now - last);
		{
			std::lock_guard<std::mutex> lock(fLock);
			if (!builder.Paused())
				fState.elapsed += now - last;
			fState.phase = builder.Phase();
			fState.lastLine = builder.LastLine();
		}
		last = now;
		_Wait(0.25);
	}

	_Finish(job, builder, outDir);
	EmptyDirectory(outDir);
	std::lock_guard<std::mutex> lock(fLock);
	fState.hasJob = false;
	return true;
}


void
LivePool::_Finish(const PortalJob& job, Builder& builder,
	const std::string& outDir)
{
	std::string log = builder.Log();
	std::vector<std::string> packages = PackagesIn(outDir);
	std::string what = job.port + " " + job.version;

	int extras = 0;
	std::string failure;
	if (builder.Killed())
		failure = "the build command was killed";
	else if (builder.ExitCode() != 0) {
		char buffer[64];
		snprintf(buffer, sizeof(buffer), "the build command exited with %d",
			builder.ExitCode());
		failure = buffer;
	} else if (packages.empty())
		failure = "the build command made no packages";

	if (failure.empty()) {
		{
			std::lock_guard<std::mutex> lock(fLock);
			fState.state = kLiveUploading;
			fState.message = "Uploading " + what;
			fState.phase = kSigning;
			fState.toUpload = (int)packages.size();
		}
		for (size_t i = 0; i < packages.size(); i++) {
			bool extra;
			PortalStatus status = fPortal.Upload(job.id, packages[i], &extra);
			if (extra)
				extras++;
			if (status != kPortalOk) {
				failure = "uploading " + packages[i].substr(
					packages[i].rfind('/') + 1) + " failed: "
					+ fPortal.LastError();
				break;
			}
			std::lock_guard<std::mutex> lock(fLock);
			fState.uploaded = (int)i + 1;
		}
	}

	_SetState(kLiveReporting, "Reporting " + what);
	{
		std::lock_guard<std::mutex> lock(fLock);
		fState.builds++;
	}

	if (failure.empty()) {
		PortalStatus status = fPortal.Complete(job.id, log);
		if (status == kPortalOk) {
			// The coordinator publishes once another build matches this one.
			int own = (int)packages.size() - extras;
			char buffer[96];
			snprintf(buffer, sizeof(buffer), "%d package%s", own,
				own == 1 ? "" : "s");
			std::string text = what + " built: " + buffer;
			if (extras > 0) {
				snprintf(buffer, sizeof(buffer), " (and %d dependenc%s, "
					"not published)", extras, extras == 1 ? "y" : "ies");
				text += buffer;
			}
			_Event(kLiveSucceeded, text + ", to be checked against "
				"another build");
			std::lock_guard<std::mutex> lock(fLock);
			fState.succeeded++;
			fState.built.push_back(job.port);
			if (fState.built.size() > 200)
				fState.built.erase(fState.built.begin());
			return;
		}
		if (status == kPortalConflict || status == kPortalForbidden) {
			_Event(kLiveProblem, what + ": the coordinator had given the job "
				"to another client (" + fPortal.LastError() + ")");
			std::lock_guard<std::mutex> lock(fLock);
			fState.failed++;
			return;
		}
		failure = "completing the job failed: " + fPortal.LastError();
	}

	// A full disk is this machine's problem, not the port's: give the job
	// back for another client rather than fail it (and wait for space).
	if (log.find("No space left on device") != std::string::npos) {
		fPortal.Release(job.id, "no space left on the build machine's disk",
			log);
		_Event(kLiveProblem, what + ": the disk filled up, gave the job back");
		std::lock_guard<std::mutex> lock(fLock);
		fState.failed++;
		return;
	}

	PortalStatus status = fPortal.Fail(job.id, failure, log);
	_Event(kLiveFailed, what + ": " + failure
		+ (status == kPortalOk ? "" : " (and reporting it failed: "
			+ fPortal.LastError() + ")"));
	std::lock_guard<std::mutex> lock(fLock);
	fState.failed++;
}


const char*
HaikuPorterBuildScript()
{
	return
		"#!/bin/sh\n"
		"# Written by Awase: builds a RenkuOSPorts port with HaikuPorter, in\n"
		"# the x86 build VM or natively. <script> <port> [<version>] <outdir>\n"
		"set -e\n"
		"port=$1 version=$2 out=$3\n"
		"url=${RENKUPORTS_PORTS_URL:-https://github.com/RenkuOS/RenkuOSPorts.git}\n"
		"ref=${RENKUPORTS_PORTS_REF:-main}\n"
		"A=${AWASE_DIR:-/boot/home/awase}\n"
		"conf=${AWASE_CONF:-/boot/home/config/settings/haikuports.conf}\n"
		"arch=${AWASE_ARCH:-x86_gcc2}\n"
		"# One ports tree per architecture: HaikuPorter's dependency cache in\n"
		"# the tree breaks when it is used for another one. x86_gcc2 keeps the\n"
		"# tree it always had.\n"
		"T=$A/ports; [ \"$arch\" = x86_gcc2 ] || T=$A/ports-$arch\n"
		"mkdir -p \"$A\" \"$out\"\n"
		"# Over SSH (the x86 VM) or from a launch daemon there is no\n"
		"# LIBRARY_PATH, and HaikuPorter passes on what it gets: a recipe that\n"
		"# adds to it (llvm) then loses the system's libraries, and its build\n"
		"# tools fail to load (libcurl can't find libnghttp2). Use the system's\n"
		"# default, as /boot/system/boot/SetupEnvironment sets it for shells.\n"
		"[ -n \"${LIBRARY_PATH:-}\" ] || export LIBRARY_PATH=\"%A/lib:$HOME/config/non-packaged/lib:$HOME/config/lib:/boot/system/non-packaged/lib:/boot/system/lib\"\n"
		"# A build that is killed, or a machine that stops, leaves HaikuPorter's\n"
		"# chroot in the port's work folder, its file systems still mounted;\n"
		"# the next build of the port then waits forever for its packages to\n"
		"# be activated. Unmount and remove such folders before and after each\n"
		"# build (work folders without a chroot are left alone).\n"
		"clean() {\n"
		"\tfor w in \"$T\"/*/*/work-*; do\n"
		"\t\t[ -d \"$w/dev\" ] || [ -d \"$w/boot\" ] || continue\n"
		"\t\tfor m in \"$w/dev\" \"$w/boot/system\" \"$w/boot/home/config\"; do\n"
		"\t\t\tunmount \"$m\" 2>/dev/null || :\n"
		"\t\tdone\n"
		"\t\trm -rf \"$w\" || :\n"
		"\tdone\n"
		"}\n"
		"unchroot() {\n"
		"\tfor w in \"$T\"/*/*/work-*; do\n"
		"\t\t[ -d \"$w/dev\" ] || [ -d \"$w/boot\" ] || continue\n"
		"\t\tfor m in \"$w/dev\" \"$w/boot/system\" \"$w/boot/home/config\"; do\n"
		"\t\t\tunmount \"$m\" 2>/dev/null || :\n"
		"\t\tdone\n"
		"\t\trm -rf \"$w/dev\" \"$w/boot\" || :\n"
		"\tdone\n"
		"}\n"
		"# The port's own work folder goes too, chroot or not: one left by a\n"
		"# build killed while unpacking makes HaikuPorter skip the unpack and\n"
		"# fail, and after a build it only takes up space (GBs for llvm).\n"
		"cleanport() {\n"
		"\tfor r in \"$T\"/*/*/\"$port\"-${version:-*}.recipe; do\n"
		"\t\t[ -f \"$r\" ] || continue\n"
		"\t\tv=${r##*/$port-}\n"
		"\t\tw=${r%/*}/work-${v%.recipe}\n"
		"\t\tfor m in \"$w/dev\" \"$w/boot/system\" \"$w/boot/home/config\"; do\n"
		"\t\t\tunmount \"$m\" 2>/dev/null || :\n"
		"\t\tdone\n"
		"\t\trm -rf \"$w\" || :\n"
		"\tdone\n"
		"}\n"
		"for tool in git haikuporter; do\n"
		"\tcommand -v $tool >/dev/null || pkgman install -y $tool\n"
		"done\n"
		"if [ ! -d \"$T/.git\" ]; then\n"
		"\tgit clone -q --depth 1 --branch \"$ref\" \"$url\" \"$T\"\n"
		"else\n"
		"\tgit -C \"$T\" fetch -q --depth 1 origin \"$ref\"\n"
		"\tgit -C \"$T\" checkout -q -f FETCH_HEAD\n"
		"fi\n"
		"# HaikuPorter's settings must name this architecture and its tree.\n"
		"# Settings Awase wrote are rewritten when they don't; someone else's\n"
		"# are left alone, and Awase uses a file of its own instead.\n"
		"mine='PACKAGER=\"Awase <awase@localhost>\"'\n"
		"if [ -f \"$conf\" ] && ! grep -qxF \"$mine\" \"$conf\" \\\n"
		"\t\t&& ! grep -qxF \"TARGET_ARCHITECTURE=\\\"$arch\\\"\" \"$conf\"; then\n"
		"\tconf=$A/haikuports-$arch.conf\n"
		"fi\n"
		"conf_ok() {\n"
		"\tgrep -qxF \"TARGET_ARCHITECTURE=\\\"$arch\\\"\" \"$1\" \\\n"
		"\t\t&& grep -qxF \"TREE_PATH=\\\"$T\\\"\" \"$1\"\n"
		"}\n"
		"if [ ! -f \"$conf\" ] || { grep -qxF \"$mine\" \"$conf\" && ! conf_ok \"$conf\"; }; then\n"
		"\tcat > \"$conf\" <<EOF\n"
		"TREE_PATH=\"$T\"\n"
		"PACKAGER=\"Awase <awase@localhost>\"\n"
		"TARGET_ARCHITECTURE=\"$arch\"\n"
		"ALLOW_UNTESTED=\"yes\"\n"
		"EOF\n"
		"\t[ \"$arch\" != x86_gcc2 ] \\\n"
		"\t\t|| echo 'SECONDARY_TARGET_ARCHITECTURES=\"x86\"' >> \"$conf\"\n"
		"fi\n"
		"spec=$port\n"
		"[ -z \"$version\" ] || spec=$port-$version\n"
		"# Out of memory, a kernel without an OOM killer fails page faults and\n"
		"# the build's programs crash (llvm at 8 jobs in 8 GB): there, run no\n"
		"# more jobs than there are 1.5 GB of memory for. A kernel with one\n"
		"# (it logs \"oom_killer: on\" at boot) quits the biggest program\n"
		"# instead, and the retry below carries on, so all cores are used.\n"
		"# shortcut: the boot line is looked for in the syslog, which rotates;\n"
		"# after a long uptime the cap may come back until the next boot.\n"
		"jobs=${AWASE_CORES:-2}\n"
		"mem=$(sysinfo -mem 2>/dev/null | sed -n '1s/.* \\([0-9][0-9]*\\))$/\\1/p')\n"
		"if cat /var/log/syslog.old /var/log/syslog 2>/dev/null \\\n"
		"\t\t| grep -q 'oom_killer: on'; then\n"
		"\tmem=\n"
		"fi\n"
		"if [ -n \"$mem\" ]; then\n"
		"\tfit=$((mem / 1610612736)); [ $fit -ge 1 ] || fit=1\n"
		"\t[ $jobs -le $fit ] || { echo \"awase: $jobs jobs need more memory; running $fit\"; jobs=$fit; }\n"
		"fi\n"
		"stamp=$A/stamp.$$\n"
		"clean\n"
		"cleanport\n"
		"trap 'clean; cleanport; rm -f \"$stamp\"' EXIT\n"
		"trap 'exit 1' HUP INT TERM\n"
		"touch \"$stamp\"\n"
		"cd \"$T\"\n"
		"# Downloads in HaikuPorter fail now and then (\"Interrupted system\n"
		"# call\"): try a build three times before calling it failed\n"
		"n=0\n"
		"until haikuporter --config=\"$conf\" -y --no-source-packages"
		" --get-dependencies -j\"$jobs\" \"$spec\"; do\n"
		"\tn=$((n + 1))\n"
		"\t[ $n -lt 3 ] || exit 1\n"
		"\techo \"awase: HaikuPorter failed; trying again ($n)\"\n"
		"\t# a failed attempt keeps its chroot \"for inspection\", and the\n"
		"\t# next one would wait forever for its packages: remove the chroots\n"
		"\t# but keep the sources and build trees, so the build carries on\n"
		"\t# where it stopped (hours, for swift)\n"
		"\tunchroot\n"
		"\tsleep 10\n"
		"done\n"
		"find \"$T/packages\" -name '*.hpkg' -newer \"$stamp\" -exec cp {} \"$out\" \\;\n"
		"rm -f \"$stamp\"\n"
		"ls \"$out\"/*.hpkg >/dev/null\n";
}


}	// namespace awase
