// Copyright 2013 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ELECTRON_SHELL_BROWSER_MEDIA_MEDIA_RESOURCE_GETTER_IMPL_H_
#define ELECTRON_SHELL_BROWSER_MEDIA_MEDIA_RESOURCE_GETTER_IMPL_H_

#include <cstdint>
#include <map>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "content/public/browser/global_routing_id.h"
#include "url/gurl.h"

namespace content {
class BrowserContext;
}  // namespace content

namespace net {
class IOBufferWithSize;
class SiteForCookies;
}  // namespace net

namespace url {
class Origin;
}  // namespace url

namespace electron {

// Reads blob data, and finds the cookies and the HTTP auth credentials for a
// media URL, for media that is fetched outside of Chromium. Created and used
// on the UI thread. Every callback runs once, on the UI thread, also when the
// getter is destroyed first.
class MediaResourceGetterImpl {
 public:
  // Runs with the bytes read, or with null if the blob can't be read.
  using GetMediaDataCB =
      base::OnceCallback<void(scoped_refptr<net::IOBufferWithSize>)>;

  // Runs with the cookie header value, and the user name and password of the
  // basic auth credentials. Each is empty if there is none.
  using GetMediaResourceCB = base::OnceCallback<
      void(const std::string&, const std::u16string&, const std::u16string&)>;

  explicit MediaResourceGetterImpl(content::BrowserContext* browser_context);
  ~MediaResourceGetterImpl();

  MediaResourceGetterImpl(const MediaResourceGetterImpl&) = delete;
  MediaResourceGetterImpl& operator=(const MediaResourceGetterImpl&) = delete;

  // Gets the cookies that a request to `url` from the frame `frame_id` would
  // send, and the basic auth credentials cached for `url` in its network
  // context.
  void GetMediaResource(const content::GlobalRenderFrameHostId& frame_id,
                        const GURL& url,
                        const net::SiteForCookies& site_for_cookies,
                        const url::Origin& top_frame_origin,
                        GetMediaResourceCB callback);

  // Reads up to `size` bytes at `location` from the blob that `blob_url`
  // refers to.
  void ReadMediaData(const GURL& blob_url,
                     uint64_t location,
                     uint64_t size,
                     GetMediaDataCB callback);

 private:
  using GetCookieCB = base::OnceCallback<void(const std::string&)>;
  using GetAuthCredentialsCB =
      base::OnceCallback<void(const std::u16string&, const std::u16string&)>;

  void GetCookies(const content::GlobalRenderFrameHostId& frame_id,
                  const GURL& url,
                  const net::SiteForCookies& site_for_cookies,
                  const url::Origin& top_frame_origin,
                  GetCookieCB callback);
  void GetAuthCredentials(const content::GlobalRenderFrameHostId& frame_id,
                          const GURL& url,
                          GetAuthCredentialsCB callback);
  void OnGotCookies(const content::GlobalRenderFrameHostId& frame_id,
                    const GURL& url,
                    GetMediaResourceCB callback,
                    const std::string& cookies);

  void CacheBlobUuid(const GURL& blob_url, const std::string& uuid);

  const raw_ptr<content::BrowserContext> browser_context_;

  // Resolving a blob URL clones a Mojo Blob endpoint whose watcher state is
  // owned by the pipe stored in BlobUrlRegistry, so it accumulates until the
  // URL is revoked. Cache the resolved UUID to keep that to once per URL.
  std::map<GURL, std::string> blob_url_to_uuid_;

  base::WeakPtrFactory<MediaResourceGetterImpl> weak_factory_{this};
};

}  // namespace electron

#endif  // ELECTRON_SHELL_BROWSER_MEDIA_MEDIA_RESOURCE_GETTER_IMPL_H_
