/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */
#ifndef AWASE_PORTAL_H
#define AWASE_PORTAL_H

// The build-client API of the RenkuOSPorts portal
// (github.com/Druware/RenkuOSPorts-Portal, src/RenkuPorts.Server/Endpoints/
// BuildClientApi.cs, as of commit 4d4d2be):
//
//   POST /api/client/token              { clientId, secret } -> { accessToken }
//   GET  /api/client/me                 this client, and the ports repository
//                                       to build from (portsRepo, or null)
//   POST /api/client/jobs/next          the next queued job for the client's
//                                       platform (a build of it), or 204
//   POST /api/client/jobs/{id}/packages multipart: sha256 and buildDate
//                                       fields, then the 'file' part
//   POST /api/client/jobs/{id}/complete { log }: the build is done; the
//                                       coordinator compares it with another
//                                       build of the job before publishing
//   POST /api/client/jobs/{id}/fail     { summary, log }: fails the job
//   POST /api/client/jobs/{id}/release  { reason, log }: gives the job back
//                                       without a result (client stopped)
//   GET  /api/repo/{platform}/packages  the published packages (public,
//                                       paged: { items, total, ... })

#include <stdint.h>

#include <string>
#include <vector>


namespace awase {


// The CA bundle libcurl should use, or NULL for its own: a static awase-tui
// runs on distributions that keep the bundle elsewhere than its build host.
const char*		CaBundle();



enum PortalStatus {
	kPortalOk,
	kPortalNoWork,			// 204 from next
	kPortalUnauthorized,	// 401: wrong id or secret, or the client was disabled
	kPortalForbidden,		// 403: another client holds the job
	kPortalConflict,		// 409: the job isn't ours any more, or a package differs
	kPortalBadRequest,		// 400
	kPortalServerError,		// 5xx or a reply we couldn't read
	kPortalNetworkError,	// no reply at all
};


struct PortalJob {
	int64_t				id;
	std::string			port;
	std::string			version;
	std::string			category;
	std::string			recipePath;
	std::string			platform;
	int					build;			// which build of the job this is, from 1
};


struct PortalPackage {
	std::string			fileName;
	std::string			portName;
	std::string			builtBy;
	std::string			uploadedAt;		// ISO 8601
	int64_t				size;
	// "verified" (matching builds from different clients), "self-verified"
	// (matching builds from one client), "override" (an admin approved
	// builds that differ) or empty (imported, or older than verification).
	std::string			verification;

			bool			Matched() const
								{ return verification == "verified"
									|| verification == "self-verified"; }
};


class PortalClient {
public:
								PortalClient();
								~PortalClient();

			void				Configure(const std::string& server,
									const std::string& clientId,
									const std::string& secret);

			PortalStatus		Authenticate();
			// The ports repository the coordinator builds from; both empty
			// when it reads a local tree.
			// The ports repository to build from, and the job the
			// coordinator has this client building (0 for none).
			PortalStatus		PortsRepo(std::string& url,
									std::string& branch,
									int64_t* currentJob = NULL);
			PortalStatus		Next(PortalJob& job);
			// extra: the package isn't the job's port's (a dependency the
			// build made), so the coordinator records it but won't publish it.
			PortalStatus		Upload(int64_t job, const std::string& path,
									bool* extra = NULL);
			PortalStatus		Complete(int64_t job, const std::string& log);
			PortalStatus		Fail(int64_t job, const std::string& summary,
									const std::string& log);
			// Gives the job back to the queue without failing it. A
			// coordinator without the release route gets a fail with
			// "infrastructure: <reason>" instead, as the portal's clients do.
			PortalStatus		Release(int64_t job, const std::string& reason,
									const std::string& log);
			PortalStatus		RecentPackages(const std::string& platform,
									std::vector<PortalPackage>& packages);

			// The platform the coordinator gave this client (from its token).
			const std::string&	Platform() const { return fPlatform; }
			// A short reason for the last failure, for the window.
			const std::string&	LastError() const { return fLastError; }

	static	const char*			StatusName(PortalStatus status);

private:
			PortalStatus		_Request(const std::string& method,
									const std::string& path,
									const std::string& jsonBody,
									bool authorized, std::string& reply,
									long* httpCode = NULL);
			PortalStatus		_Authorized(const std::string& method,
									const std::string& path,
									const std::string& jsonBody,
									std::string& reply, long* httpCode = NULL);
			PortalStatus		_Status(long httpCode, const std::string& reply);

			std::string			fServer;
			std::string			fClientId;
			std::string			fSecret;
			std::string			fToken;
			std::string			fPlatform;
			std::string			fLastError;
};


}	// namespace awase


#endif	// AWASE_PORTAL_H
