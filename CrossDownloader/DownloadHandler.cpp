#include "stdafx.h"
#include "DownloadHandler.h"
#include <QNetworkReply>
#include <QNetworkDiskCache>
#include <QStandardPaths>
#include <QSslConfiguration>
#include <QThread>

DownloadHandler::DownloadHandler()
	:currentDownloads(0)
	, maxConcurrentDownloads(3)
	, m_stop(false)
{
	// ?? QVector<int> ????????????
	qRegisterMetaType<QVector<int>>("QVector<int>");
	
	// ?? SSL ??
	if (!QSslSocket::supportsSsl()) {
		qWarning() << "SSL is not supported. OpenSSL libraries are missing.";
		qWarning() << "Build version:" << QSslSocket::sslLibraryBuildVersionString();
		qWarning() << "Runtime version:" << QSslSocket::sslLibraryVersionString();
		qWarning() << "HTTPS downloads may fail. Please install OpenSSL.";
	} else {
		qDebug() << "SSL is supported. Version:" << QSslSocket::sslLibraryVersionString();
	}
}


DownloadHandler::~DownloadHandler()
{
	
}

int DownloadHandler::download(int id, const QString &url, const QString &filePath) 
{
	// ?????? Range ???????
	QUrl downloadUrl(url);
	qint64 fileSize = 0;
	bool supportsRange = checkRangeSupport(downloadUrl, fileSize);
	
	// ?????? 10MB ??? Range????????
	const qint64 MULTITHREAD_THRESHOLD = 10 * 1024 * 1024; // 10MB
	bool useMultiThread = supportsRange && fileSize > MULTITHREAD_THRESHOLD;
	
	if (useMultiThread) {
		qDebug() << "Using multi-thread download for ID" << id << "Size:" << fileSize;
		return downloadLargeFile(id, downloadUrl, filePath, fileSize);
	}
	
	// ??????????
	qDebug() << "Using single-thread download for ID" << id;
	
	// ?? thread_local ?? NetworkAccessManager??????? TCP ??
	static thread_local NetworkAccessManager* localManager = nullptr;
	if (!localManager) {
		localManager = new NetworkAccessManager();
		localManager->setAutoDeleteReplies(false); // ???? reply
		
		// ??????
		QNetworkDiskCache *cache = new QNetworkDiskCache();
		cache->setCacheDirectory(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/download");
		cache->setMaximumCacheSize(100 * 1024 * 1024); // 100MB
		localManager->setCache(cache);
	}
	
	downloadUrl = localManager->resolveUrl(url);
	
	// ??? HTTPS ???? SSL?????? HTTP
	if (downloadUrl.scheme() == "https" && !QSslSocket::supportsSsl()) {
		qWarning() << "SSL not supported, trying to downgrade to HTTP for ID" << id;
		downloadUrl.setScheme("http");
	}

	QNetworkRequest request(downloadUrl);
	request.setRawHeader("Connection", "keep-alive");
	request.setRawHeader("User-Agent", AGENT);
	
	// ?? SSL??????
	if (downloadUrl.scheme() == "https" && QSslSocket::supportsSsl()) {
		QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
		sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
		sslConfig.setProtocol(QSsl::AnyProtocol);
		request.setSslConfiguration(sslConfig);
	}
	
	// ?? HTTP/2 ?????
	request.setAttribute(QNetworkRequest::HTTP2AllowedAttribute, true);
	request.setAttribute(QNetworkRequest::HttpPipeliningAllowedAttribute, true);

	QNetworkReply *reply = localManager->get(request);
	
	// ???????
	QTimer timeoutTimer;
	timeoutTimer.setSingleShot(true);
	timeoutTimer.start(120 * 1000);  // 120???

	connect(&timeoutTimer, &QTimer::timeout, [=, &timeoutTimer]() {
		qDebug() << "Download timeout for ID" << id;
		reply->abort();
		emit downloadError(id, "Download timeout");
	});
	
	emit downloadStart(id);

	QEventLoop loop;
	bool downloadCanceled = false;
	bool downloadError = false;
	
	connect(reply, &QNetworkReply::downloadProgress, this, [&](qint64 bytesReceived, qint64 bytesTotal) {
		timeoutTimer.start(120 * 1000); // ??????????
		emit downloadProgress(id, bytesReceived, bytesTotal);
	});

	connect(reply, &QNetworkReply::finished, [&]() {
		timeoutTimer.stop();
		loop.quit();
	});
	
	connect(reply, &QNetworkReply::errorOccurred, [&](QNetworkReply::NetworkError code) {
		qDebug() << "Network error occurred" << code << reply->errorString();
		timeoutTimer.stop();
		downloadError = true;
		emit this->downloadError(id, reply->errorString());
		reply->disconnect();
		loop.quit();
	});

	// ??????????????
	QFutureWatcher<int>* watcher = nullptr;
	{
		QMutexLocker locker(&m_mutex);
		if (m_watchers.contains(id)) {
			watcher = m_watchers.value(id);
		}
	}
	
	if (watcher) {
		connect(watcher, &QFutureWatcherBase::canceled, [&]() {
			qDebug() << "Download canceled for ID" << id;
			timeoutTimer.stop();
			downloadCanceled = true;
			reply->abort();
			loop.quit();
		});

		connect(watcher, &QFutureWatcherBase::finished, [&]() {
			qDebug() << "Download watcher finished for ID" << id;
		});
	}
	
	// ??????
	loop.exec();

	bool success = false;
	if (!downloadCanceled && !downloadError && reply->error() == QNetworkReply::NoError) {
		if (saveFile(reply, filePath)) {
			// ?????100%
			qint64 totalSize = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
			if (totalSize > 0) {
				emit downloadProgress(id, totalSize, totalSize);
			}
			
			// ?????????????
			QThread::msleep(50);
			
			emit downloadFinished(id);
			success = true;
		}
	}

	// ????
	reply->deleteLater();
	return success ? id : -1;
}

bool DownloadHandler::avaliable()
{
	QMutexLocker locker(&m_mutex);
	return currentDownloads < maxConcurrentDownloads;
}

bool DownloadHandler::saveFile(QNetworkReply *reply, QString filepath)
{
	if (reply->error() != QNetworkReply::NoError) {
		return false;
	}
	QFile file(filepath);
	if (file.open(QIODevice::WriteOnly)){
		//file.write(reply->readAll());
		while (!reply->atEnd()) {
			file.write(reply->read(20485760)); // Öð¿éÐ´Èë20m
		}
		file.close();
		return true;
	}

	return false;
}

void DownloadHandler::removeWatcher(int id)
{
	qDebug() << "[DownloadHandler::removeWatcher]" << id;
	QMutexLocker locker(&m_mutex);
	if (m_watchers.contains(id)) {
		m_watchers.take(id)->deleteLater();
	}
	m_queueIDs.removeAll(id);
}

void DownloadHandler::startDownload(int id, const QString &url, const QString &filePath) 
{
	// ??????????
	{
		QMutexLocker locker(&m_mutex);
		
		// ?????????
		if (m_watchers.contains(id)) {
			qDebug() << "Download already started for ID" << id;
			return;
		}
		
		// ??????
		currentDownloads++;
	}
	
	qDebug() << "DownloadHandler::startDownload" << id << "current downloads:" << currentDownloads;
	
	// Use QtConcurrent to run the download function in a separate thread
	QFuture<int> future = QtConcurrent::run(this, &DownloadHandler::download, id, url, filePath);
	QFutureWatcher<int>* watcher = new QFutureWatcher<int>();
	
	// ??????? watcher
	{
		QMutexLocker locker(&m_mutex);
		m_watchers.insert(id, watcher);
	}
	
	watcher->setFuture(future);
}


void DownloadHandler::processDownloads() 
{
	qDebug() << "processDownloads: available=" << avaliable() << "queue size=" << downloadQueue.size() << "current=" << currentDownloads;
	
	while (avaliable()) {
		DownloadInfo downloadInfo;
		
		// ????????????
		{
			QMutexLocker locker(&m_mutex);
			if (downloadQueue.isEmpty()) {
				break;
			}
			downloadInfo = downloadQueue.dequeue();
		}
		
		// ???????????status=0?
		if (downloadInfo.status == 0) {
			qDebug() << "Starting download for ID" << downloadInfo.id;
			startDownload(downloadInfo.id, downloadInfo.url, downloadInfo.filePath);
		} else {
			qDebug() << "Skipping task with status" << downloadInfo.status << "for ID" << downloadInfo.id;
			// ???ID???
			{
				QMutexLocker locker(&m_mutex);
				m_queueIDs.removeAll(downloadInfo.id);
			}
		}
	}
}

void DownloadHandler::stopAll()
{
	m_stop = true;
	
	// ????????? watcher IDs
	QList<int> ids;
	{
		QMutexLocker locker(&m_mutex);
		ids = m_watchers.keys();
	}
	
	foreach(auto id, ids) {
		stop(id);
	}
	
	// ?????????
	{
		QMutexLocker locker(&m_mutex);
		downloadQueue.clear();
		m_queueIDs.clear();
	}
}

void DownloadHandler::stop(int id) 
{
	qDebug() << ">>>stop" << id;
	
	QFutureWatcher<int>* watcher = nullptr;
	
	// ??????? watcher
	{
		QMutexLocker locker(&m_mutex);
		if (m_watchers.contains(id)) {
			watcher = m_watchers.take(id);
			// ???????QList ?? removeOne?
			m_queueIDs.removeOne(id);
		}
	}
	
	if (watcher) {
		// ?? future
		watcher->cancel();
		
		// ?? watcher ??????? crash
		watcher->waitForFinished();
		
		// ????
		watcher->deleteLater();
		
		qDebug() << "Download canceled for ID" << id;
	}
}

void DownloadHandler::resume()
{
	m_stop = false;
	processDownloads();
}

void DownloadHandler::remove(int id)
{
	//remove from queue
	stop(id);
	foreach(DownloadInfo item, downloadQueue) {
		//if (id_ == id) {
		//	downloadQueue.removeOne(item);
		//}
	}

}

// ===================== ????????? =====================

bool DownloadHandler::checkRangeSupport(const QUrl &url, qint64 &fileSize)
{
	static thread_local NetworkAccessManager* localManager = nullptr;
	if (!localManager) {
		localManager = new NetworkAccessManager();
	}
	
	// ??? HTTPS ???? SSL?????? HTTP
	QUrl requestUrl = url;
	if (url.scheme() == "https" && !QSslSocket::supportsSsl()) {
		qWarning() << "SSL not supported, trying to downgrade to HTTP";
		requestUrl.setScheme("http");
	}
	
	QNetworkRequest request(requestUrl);
	request.setRawHeader("Connection", "keep-alive");
	request.setRawHeader("User-Agent", AGENT);
	
	// ?? SSL??????
	if (requestUrl.scheme() == "https" && QSslSocket::supportsSsl()) {
		QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
		sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
		sslConfig.setProtocol(QSsl::AnyProtocol);
		request.setSslConfiguration(sslConfig);
	}
	
	QNetworkReply *reply = localManager->head(request);
	QEventLoop loop;
	connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
	loop.exec();
	
	bool supportsRange = false;
	fileSize = 0;
	
	if (reply->error() == QNetworkReply::NoError) {
		// ?????? Range
		QVariant acceptRanges = reply->rawHeader("Accept-Ranges");
		supportsRange = (acceptRanges.toString().toLower() == "bytes");
		
		// ??????
		QVariant contentLength = reply->header(QNetworkRequest::ContentLengthHeader);
		if (contentLength.isValid()) {
			fileSize = contentLength.toLongLong();
		}
		
		qDebug() << "Range support:" << supportsRange << "File size:" << fileSize;
	}
	else {
		qDebug() << "HEAD request failed:" << reply->errorString();
	}
	
	reply->deleteLater();
	return supportsRange;
}

QPair<int, QByteArray> DownloadHandler::downloadChunk(int chunkIndex, const QUrl &url, qint64 start, qint64 end)
{
	const int maxRetryCount = 2;
	int retryCount = 0;
	
	while (retryCount <= maxRetryCount) {
		// ??????? NetworkAccessManager
		static thread_local NetworkAccessManager* localManager = nullptr;
		if (!localManager) {
			localManager = new NetworkAccessManager();
			localManager->setAutoDeleteReplies(false);
		}
		
		// ??? HTTPS ???? SSL?????? HTTP
		QUrl requestUrl = url;
		if (url.scheme() == "https" && !QSslSocket::supportsSsl()) {
			requestUrl.setScheme("http");
		}
		
		QNetworkRequest request(requestUrl);
		request.setRawHeader("Connection", "keep-alive");
		request.setRawHeader("User-Agent", AGENT);
		
		// ?? SSL??????
		if (requestUrl.scheme() == "https" && QSslSocket::supportsSsl()) {
			QSslConfiguration sslConfig = QSslConfiguration::defaultConfiguration();
			sslConfig.setPeerVerifyMode(QSslSocket::VerifyNone);
			sslConfig.setProtocol(QSsl::AnyProtocol);
			request.setSslConfiguration(sslConfig);
		}
		
		// ?? Range ?
		QString rangeHeader = QString("bytes=%1-%2").arg(start).arg(end);
		request.setRawHeader("Range", rangeHeader.toUtf8());
		
		// ?? HTTP/2 ?????
		request.setAttribute(QNetworkRequest::HTTP2AllowedAttribute, true);
		request.setAttribute(QNetworkRequest::HttpPipeliningAllowedAttribute, true);
		
		QNetworkReply *reply = localManager->get(request);
		
		QEventLoop loop;
		QTimer timeoutTimer;
		timeoutTimer.setSingleShot(true);
		timeoutTimer.start(30000); // 30???
		
		bool downloadSuccess = false;
		
		connect(&timeoutTimer, &QTimer::timeout, [&]() {
			qDebug() << "Chunk" << chunkIndex << "timeout. Retrying...";
			reply->abort();
			loop.quit();
		});
		
		connect(reply, &QNetworkReply::finished, [&]() {
			timeoutTimer.stop();
			if (reply->error() == QNetworkReply::NoError) {
				downloadSuccess = true;
			}
			loop.quit();
		});
		
		connect(reply, &QNetworkReply::errorOccurred, [&](QNetworkReply::NetworkError code) {
			qDebug() << "Chunk" << chunkIndex << "error:" << reply->errorString();
			timeoutTimer.stop();
			loop.quit();
		});
		
		loop.exec();
		
		if (downloadSuccess) {
			QByteArray data = reply->readAll();
			reply->deleteLater();
			if (!data.isEmpty()) {
				return qMakePair(chunkIndex, data);
			}
		}
		
		reply->deleteLater();
		++retryCount;
	}
	
	qDebug() << "All retries failed for chunk" << chunkIndex;
	return qMakePair(chunkIndex, QByteArray());
}

int DownloadHandler::downloadLargeFile(int id, const QUrl &url, const QString &filePath, qint64 fileSize)
{
	emit downloadStart(id);
	
	// ?????????
	const qint64 CHUNK_SIZE = 2 * 1024 * 1024; // ?? 2MB
	int chunkCount = (fileSize + CHUNK_SIZE - 1) / CHUNK_SIZE;
	
	qDebug() << "Downloading" << fileSize << "bytes in" << chunkCount << "chunks";
	
	// ????????
	QList<QPair<qint64, qint64>> ranges;
	for (int i = 0; i < chunkCount; ++i) {
		qint64 start = i * CHUNK_SIZE;
		qint64 end = qMin(start + CHUNK_SIZE - 1, fileSize - 1);
		ranges.append(qMakePair(start, end));
	}
	
	// ?? QtConcurrent ???? - ? Qt 5.15 ??
	QAtomicInt completedChunks(0);
	
	// ?? std::function ?? lambda ??????
	std::function<QPair<int, QByteArray>(const QPair<qint64, qint64>&)> downloadFunc = 
		[this, url, &ranges, &completedChunks, fileSize, id](const QPair<qint64, qint64> &range) -> QPair<int, QByteArray> {
		int index = ranges.indexOf(range);
		QPair<int, QByteArray> result = downloadChunk(index, url, range.first, range.second);
		
		// ???????????
		int completed = completedChunks.fetchAndAddOrdered(1) + 1;
		qint64 bytesReceived = 0;
		for (int i = 0; i < completed && i < ranges.size(); ++i) {
			bytesReceived += (ranges[i].second - ranges[i].first + 1);
		}
		emit downloadProgress(id, bytesReceived, fileSize);
		
		return result;
	};
	
	//
	QFuture<QPair<int, QByteArray>> future = QtConcurrent::mapped(ranges, downloadFunc);
	future.waitForFinished();
	
	// ????
	QMap<int, QByteArray> chunks;
	QList<QPair<int, QByteArray>> results = future.results();
	for (const auto &result : results) {
		if (!result.second.isEmpty()) {
			chunks.insert(result.first, result.second);
		}
	}
	
	// ?????
	if (chunks.size() != chunkCount) {
		qDebug() << "Download incomplete:" << chunks.size() << "/" << chunkCount;
		emit downloadError(id, "Download incomplete");
		return -1;
	}
	
	// ????
	QFile file(filePath);
	if (!file.open(QIODevice::WriteOnly)) {
		qDebug() << "Failed to open file for writing:" << filePath;
		emit downloadError(id, "Cannot write file");
		return -1;
	}
	
	for (int i = 0; i < chunkCount; ++i) {
		const QByteArray &data = chunks[i];
		if (file.write(data) != data.size()) {
			qDebug() << "Failed to write chunk" << i;
			file.close();
			QFile::remove(filePath);
			emit downloadError(id, "Write error");
			return -1;
		}
	}
	
	file.close();
	qDebug() << "Large file downloaded successfully:" << filePath;
	
	// ???????100%
	emit downloadProgress(id, fileSize, fileSize);
	
	// ?????????????
	QThread::msleep(50);
	
	emit downloadFinished(id);
	return id;
}
