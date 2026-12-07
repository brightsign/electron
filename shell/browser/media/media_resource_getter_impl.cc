// Copyright 2013 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "shell/browser/media/media_resource_getter_impl.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/task/sequenced_task_runner.h"
#include "content/browser/renderer_host/render_frame_host_impl.h"  // nogncheck
#include "content/browser/storage_partition_impl.h"                // nogncheck
#include "content/public/browser/browser_context.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "content/public/browser/cookie_access_details.h"
#include "content/public/browser/global_routing_id.h"
#include "content/public/browser/render_process_host.h"
#include "content/public/browser/storage_partition.h"
#include "ipc/constants.mojom.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "net/base/auth.h"
#include "net/base/io_buffer.h"
#include "net/base/isolation_info.h"
#include "net/base/net_errors.h"
#include "net/cookies/cookie_setting_override.h"
#include "net/cookies/site_for_cookies.h"
#include "net/storage_access_api/status.h"
#include "services/network/public/mojom/network_context.mojom.h"
#include "services/network/public/mojom/restricted_cookie_manager.mojom.h"
#include "storage/browser/blob/blob_data_handle.h"
#include "storage/browser/blob/blob_reader.h"
#include "storage/browser/blob/blob_storage_context.h"
#include "storage/browser/blob/blob_url_registry.h"
#include "storage/browser/blob/blob_url_utils.h"
#include "third_party/blink/public/mojom/blob/blob.mojom.h"
#include "url/origin.h"

namespace electron {

namespace {

/***************************************
 *       COOKIES AND AUTH              *
 ***************************************/

// Returns a cookie manager for `url`, which applies the cookie policies of the
// browser context and of `render_frame_host`, if there is one.
mojo::PendingRemote<network::mojom::RestrictedCookieManager>
GetRestrictedCookieManagerForContext(
    content::BrowserContext* browser_context,
    const GURL& url,
    net::IsolationInfo isolation_info,
    content::RenderFrameHostImpl* render_frame_host) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);

  mojo::PendingRemote<network::mojom::RestrictedCookieManager> pipe;
  static_cast<content::StoragePartitionImpl*>(
      browser_context->GetDefaultStoragePartition())
      ->CreateRestrictedCookieManager(
          network::mojom::RestrictedCookieManagerRole::NETWORK,
          url::Origin::Create(url), std::move(isolation_info),
          /*is_service_worker=*/false,
          render_frame_host ? render_frame_host->GetProcess()->GetDeprecatedID()
                            : -1,
          render_frame_host ? render_frame_host->GetRoutingID()
                            : IPC::mojom::kRoutingIdNone,
          /*prefer_bound_cookie_context=*/false,
          render_frame_host ? render_frame_host->GetCookieSettingOverrides()
                            : net::CookieSettingOverrides(),
          /*devtools_cookie_setting_overrides=*/net::CookieSettingOverrides(),
          pipe.InitWithNewPipeAndPassReceiver(),
          render_frame_host
              ? render_frame_host->CreateCookieAccessObserver(
                    content::CookieAccessDetails::Source::kNonNavigation)
              : mojo::NullRemote());
  return pipe;
}

void ReturnCookiesAndClosePipe(
    mojo::Remote<network::mojom::RestrictedCookieManager> pipe,
    base::OnceCallback<void(const std::string&)> callback,
    uint64_t version,
    base::ReadOnlySharedMemoryRegion shared_memory_region,
    const std::string& cookies) {
  // The version and the shared memory let renderers skip IPCs; they're not
  // needed here.
  std::move(callback).Run(cookies);
}

void ReturnAuthCredentials(
    base::OnceCallback<void(const std::u16string&, const std::u16string&)>
        callback,
    const std::optional<net::AuthCredentials>& credentials) {
  if (credentials)
    std::move(callback).Run(credentials->username(), credentials->password());
  else
    std::move(callback).Run(std::u16string(), std::u16string());
}

/***************************************
 *       BLOB READER                   *
 ***************************************/

// Reads a range of a blob on the IO thread. Owns itself until it has run its
// callback.
class BlobRangeReader {
 public:
  static void Start(std::unique_ptr<storage::BlobDataHandle> handle,
                    uint64_t location,
                    uint64_t size,
                    MediaResourceGetterImpl::GetMediaDataCB callback) {
    DCHECK_CURRENTLY_ON(content::BrowserThread::IO);
    if (!handle) {
      std::move(callback).Run(nullptr);
      return;
    }
    (new BlobRangeReader(std::move(handle), location, size,
                         std::move(callback)))
        ->CalculateSize();
  }

  BlobRangeReader(const BlobRangeReader&) = delete;
  BlobRangeReader& operator=(const BlobRangeReader&) = delete;

 private:
  friend class base::DeleteHelper<BlobRangeReader>;

  BlobRangeReader(std::unique_ptr<storage::BlobDataHandle> handle,
                  uint64_t location,
                  uint64_t size,
                  MediaResourceGetterImpl::GetMediaDataCB callback)
      : reader_(handle->CreateReader()),
        location_(location),
        size_(size),
        callback_(std::move(callback)) {}

  ~BlobRangeReader() = default;

  void CalculateSize() {
    // `reader_` only runs the callback if the result is IO_PENDING, and drops
    // it when `this` is deleted.
    switch (reader_->CalculateSize(base::BindOnce(
        &BlobRangeReader::OnSizeCalculated, base::Unretained(this)))) {
      case storage::BlobReader::Status::IO_PENDING:
        return;
      case storage::BlobReader::Status::DONE:
        OnSizeCalculated(net::OK);
        return;
      case storage::BlobReader::Status::NET_ERROR:
        Finish(nullptr);
        return;
    }
  }

  void OnSizeCalculated(int result) {
    const uint64_t total_size = reader_->total_size();
    if (result != net::OK || location_ > total_size) {
      Finish(nullptr);
      return;
    }

    // BlobReader counts the bytes read in an int.
    const uint64_t size = std::min(size_, total_size - location_);
    if (size > static_cast<uint64_t>(std::numeric_limits<int>::max()) ||
        reader_->SetReadRange(location_, size) !=
            storage::BlobReader::Status::DONE) {
      Finish(nullptr);
      return;
    }

    buffer_ = base::MakeRefCounted<net::IOBufferWithSize>(size);
    int bytes_read = 0;
    switch (reader_->Read(
        buffer_.get(), buffer_->span().size(), &bytes_read,
        base::BindOnce(&BlobRangeReader::OnRead, base::Unretained(this)))) {
      case storage::BlobReader::Status::IO_PENDING:
        return;
      case storage::BlobReader::Status::DONE:
        OnRead(bytes_read);
        return;
      case storage::BlobReader::Status::NET_ERROR:
        Finish(nullptr);
        return;
    }
  }

  // `result` is the number of bytes read, or a net error.
  void OnRead(int result) {
    if (result < 0) {
      Finish(nullptr);
      return;
    }
    // BlobReader fills the buffer up to the end of the range. Trim it anyway,
    // so the uninitialized part of the buffer can never be returned.
    const size_t bytes_read = static_cast<size_t>(result);
    if (bytes_read < buffer_->span().size()) {
      auto data = base::MakeRefCounted<net::IOBufferWithSize>(bytes_read);
      data->span().copy_from(buffer_->first(bytes_read));
      buffer_ = std::move(data);
    }
    Finish(std::move(buffer_));
  }

  void Finish(scoped_refptr<net::IOBufferWithSize> data) {
    std::move(callback_).Run(std::move(data));
    // Don't delete `reader_` while it may be running a callback.
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(FROM_HERE, this);
  }

  const std::unique_ptr<storage::BlobReader> reader_;
  const uint64_t location_;
  const uint64_t size_;
  scoped_refptr<net::IOBufferWithSize> buffer_;
  MediaResourceGetterImpl::GetMediaDataCB callback_;
};

void ReadBlobByUuidOnIO(
    content::BrowserContext::BlobContextGetter blob_context_getter,
    const std::string& uuid,
    uint64_t location,
    uint64_t size,
    MediaResourceGetterImpl::GetMediaDataCB callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::IO);
  base::WeakPtr<storage::BlobStorageContext> blob_context =
      blob_context_getter.Run();
  BlobRangeReader::Start(
      blob_context ? blob_context->GetBlobDataFromUUID(uuid) : nullptr,
      location, size, std::move(callback));
}

void OnBlobDataHandleReceived(
    uint64_t location,
    uint64_t size,
    MediaResourceGetterImpl::GetMediaDataCB callback,
    base::OnceCallback<void(const std::string&)> uuid_callback,
    std::unique_ptr<storage::BlobDataHandle> handle) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::IO);
  if (handle)
    std::move(uuid_callback).Run(handle->uuid());
  BlobRangeReader::Start(std::move(handle), location, size,
                         std::move(callback));
}

void ReadBlobFromRemoteOnIO(
    content::BrowserContext::BlobContextGetter blob_context_getter,
    mojo::PendingRemote<blink::mojom::Blob> blob,
    uint64_t location,
    uint64_t size,
    MediaResourceGetterImpl::GetMediaDataCB callback,
    base::OnceCallback<void(const std::string&)> uuid_callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::IO);
  base::WeakPtr<storage::BlobStorageContext> blob_context =
      blob_context_getter.Run();
  if (!blob_context) {
    std::move(callback).Run(nullptr);
    return;
  }
  blob_context->GetBlobDataFromBlobRemote(
      std::move(blob),
      base::BindOnce(&OnBlobDataHandleReceived, location, size,
                     std::move(callback), std::move(uuid_callback)));
}

}  // namespace

MediaResourceGetterImpl::MediaResourceGetterImpl(
    content::BrowserContext* browser_context)
    : browser_context_(browser_context) {}

MediaResourceGetterImpl::~MediaResourceGetterImpl() = default;

void MediaResourceGetterImpl::GetMediaResource(
    const content::GlobalRenderFrameHostId& frame_id,
    const GURL& url,
    const net::SiteForCookies& site_for_cookies,
    const url::Origin& top_frame_origin,
    GetMediaResourceCB callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  // Run with nothing found if `this` is destroyed before the lookups finish.
  callback = mojo::WrapCallbackWithDefaultInvokeIfNotRun(
      std::move(callback), std::string(), std::u16string(), std::u16string());
  GetCookies(frame_id, url, site_for_cookies, top_frame_origin,
             base::BindOnce(&MediaResourceGetterImpl::OnGotCookies,
                            weak_factory_.GetWeakPtr(), frame_id, url,
                            std::move(callback)));
}

void MediaResourceGetterImpl::OnGotCookies(
    const content::GlobalRenderFrameHostId& frame_id,
    const GURL& url,
    GetMediaResourceCB callback,
    const std::string& cookies) {
  GetAuthCredentials(
      frame_id, url,
      base::BindOnce(
          [](GetMediaResourceCB callback, const std::string& cookies,
             const std::u16string& username, const std::u16string& password) {
            std::move(callback).Run(cookies, username, password);
          },
          std::move(callback), cookies));
}

void MediaResourceGetterImpl::GetAuthCredentials(
    const content::GlobalRenderFrameHostId& frame_id,
    const GURL& url,
    GetAuthCredentialsCB callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  callback = base::BindPostTask(content::GetUIThreadTaskRunner({}),
                                std::move(callback));
  // The HTTP auth cache only holds credentials for http and https, and treats
  // a lookup for another scheme, such as file or data, as a programming error.
  // Without the frame there's no NetworkAnonymizationKey to look them up with.
  content::RenderFrameHost* render_frame_host =
      content::RenderFrameHost::FromID(frame_id);
  if (!url.SchemeIsHTTPOrHTTPS() || !render_frame_host) {
    ReturnAuthCredentials(std::move(callback), std::nullopt);
    return;
  }

  browser_context_->GetDefaultStoragePartition()
      ->GetNetworkContext()
      ->LookupServerBasicAuthCredentials(
          url,
          render_frame_host->GetIsolationInfoForSubresources()
              .network_anonymization_key(),
          mojo::WrapCallbackWithDefaultInvokeIfNotRun(
              base::BindOnce(&ReturnAuthCredentials, std::move(callback)),
              std::optional<net::AuthCredentials>()));
}

void MediaResourceGetterImpl::GetCookies(
    const content::GlobalRenderFrameHostId& frame_id,
    const GURL& url,
    const net::SiteForCookies& site_for_cookies,
    const url::Origin& top_frame_origin,
    GetCookieCB callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);

  // Callbacks run asynchronously in every case, to avoid reentrancy.
  callback = base::BindPostTask(content::GetUIThreadTaskRunner({}),
                                std::move(callback));

  // `url` is the media resource, not the frame, so use `top_frame_origin` as
  // the frame origin. RestrictedCookieManager does not use the frame origin.
  // The network service rejects an IsolationInfo whose `site_for_cookies` and
  // `top_frame_origin` disagree. Only an http or https `site_for_cookies` has
  // to match, so a file: page may pass an empty `top_frame_origin`.
  std::optional<net::IsolationInfo> isolation_info =
      net::IsolationInfo::CreateIfConsistent(
          net::IsolationInfo::RequestType::kOther, top_frame_origin,
          top_frame_origin, site_for_cookies);
  // RestrictedCookieManager treats an opaque origin as a bad message. The
  // caller is the main process, which may read the cookies of any site, so
  // the frame's renderer needn't be allowed to.
  if (url::Origin::Create(url).opaque() || !isolation_info) {
    std::move(callback).Run(std::string());
    return;
  }

  mojo::Remote<network::mojom::RestrictedCookieManager> cookie_manager(
      GetRestrictedCookieManagerForContext(
          browser_context_, url, std::move(*isolation_info),
          content::RenderFrameHostImpl::FromID(frame_id)));
  network::mojom::RestrictedCookieManager* cookie_manager_ptr =
      cookie_manager.get();
  // The response callback owns the pipe. If the pipe closes before the
  // response, the callback is dropped and runs with no cookies.
  cookie_manager_ptr->GetCookiesString(
      url, site_for_cookies, top_frame_origin,
      net::StorageAccessApiStatus::kAccessViaAPI,
      /*get_version_shared_memory=*/false, /*is_ad_tagged=*/false,
      /*apply_devtools_overrides=*/true,
      /*force_disable_third_party_cookies=*/false,
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          base::BindOnce(&ReturnCookiesAndClosePipe, std::move(cookie_manager),
                         std::move(callback)),
          /*version=*/0, base::ReadOnlySharedMemoryRegion(), std::string()));
}

void MediaResourceGetterImpl::ReadMediaData(const GURL& blob_url,
                                            uint64_t location,
                                            uint64_t size,
                                            GetMediaDataCB callback) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  DCHECK(callback);
  // Run with null if a step on the IO thread drops the callback.
  callback = base::BindPostTask(
      content::GetUIThreadTaskRunner({}),
      mojo::WrapCallbackWithDefaultInvokeIfNotRun(
          std::move(callback), scoped_refptr<net::IOBufferWithSize>()));

  const GURL cache_url = storage::BlobUrlUtils::ClearUrlFragment(blob_url);
  storage::BlobUrlRegistry* registry =
      static_cast<content::StoragePartitionImpl*>(
          browser_context_->GetStoragePartitionForUrl(blob_url))
          ->GetBlobUrlRegistry();
  content::BrowserContext::BlobContextGetter blob_context_getter =
      browser_context_->GetBlobStorageContext();

  // A revoked URL must stop resolving, so drop the entry once it is unmapped.
  auto cached = blob_url_to_uuid_.find(cache_url);
  if (cached != blob_url_to_uuid_.end()) {
    if (registry->IsUrlMapped(cache_url) ==
        storage::BlobUrlRegistry::MappingStatus::kIsMapped) {
      content::GetIOThreadTaskRunner({})->PostTask(
          FROM_HERE,
          base::BindOnce(&ReadBlobByUuidOnIO, std::move(blob_context_getter),
                         cached->second, location, size, std::move(callback)));
      return;
    }
    blob_url_to_uuid_.erase(cached);
  }

  mojo::PendingRemote<blink::mojom::Blob> blob =
      registry->GetBlobFromUrl(blob_url);
  if (!blob) {
    std::move(callback).Run(nullptr);
    return;
  }

  content::GetIOThreadTaskRunner({})->PostTask(
      FROM_HERE,
      base::BindOnce(
          &ReadBlobFromRemoteOnIO, std::move(blob_context_getter),
          std::move(blob), location, size, std::move(callback),
          base::BindPostTask(
              content::GetUIThreadTaskRunner({}),
              base::BindOnce(&MediaResourceGetterImpl::CacheBlobUuid,
                             weak_factory_.GetWeakPtr(), cache_url))));
}

void MediaResourceGetterImpl::CacheBlobUuid(const GURL& blob_url,
                                            const std::string& uuid) {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  blob_url_to_uuid_[blob_url] = uuid;
}

}  // namespace electron
