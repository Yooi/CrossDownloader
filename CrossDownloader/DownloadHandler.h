#pragma once
#include <qnetworkaccessmanager.h>
#include <QtConcurrent/QtConcurrent>
#include <QFuture>
#include <QMutex>

struct DownloadInfo {
	int id;
	int status;
	QString url;
	QString filePath;
	QString site;
};

class DownloadHandler :	public QObject
{
	Q_OBJECT
public:
	DownloadHandler();
	~DownloadHandler();

	void addDownload(int id, const QString &url, const QString &filePath)
	{
		if (url.isEmpty()) {
			qDebug() << "Skip empty download:" << id;
			return;
		}
		
		// 线程安全：检查和添加到队列
		{
			QMutexLocker locker(&m_mutex);
			
			// 检查是否已在队列或正在下载
			if (m_queueIDs.contains(id)) {
				qDebug() << "Skip duplicate download:" << id;
				return;
			}
			
			// 检查是否已在 watcher 中（正在下载）
			if (m_watchers.contains(id)) {
				qDebug() << "Download already in progress:" << id;
				return;
			}
			
			m_queueIDs.append(id);
			DownloadInfo downloadInfo;
			downloadInfo.id = id;
			//0 wait, 1 downloading, 2 success, 3 stop, -1 error
			downloadInfo.status = 0; // 始终设为等待状态

			downloadInfo.url = url;
			downloadInfo.filePath = filePath;
			downloadQueue.enqueue(downloadInfo);
			qDebug() << "addDownload" << filePath << id << "Queue size:" << downloadQueue.size();
		}
		
		processDownloads();
	}

	template<typename StartFunctor, typename ProgressFunctor, typename FinishFunctor, typename ErrorFunctor>
	void events(StartFunctor startFunctor, ProgressFunctor progressFunctor, FinishFunctor finishFunctor, ErrorFunctor errorFunctor) {
		disconnect();
		
		// Qt::AutoConnection 会自动检测跨线程并使用 QueuedConnection
		// 对于工作线程发出的信号，会自动在主线程执行槽函数
		connect(this, &DownloadHandler::downloadStart, startFunctor);
		connect(this, &DownloadHandler::downloadProgress, progressFunctor);
		connect(this, &DownloadHandler::downloadError, [=](int id, const QString& error) {
			errorFunctor(id, error);
			// 线程安全：减少计数器
			{
				QMutexLocker locker(&m_mutex);
				currentDownloads--;
			}
			removeWatcher(id);
			});
		connect(this, &DownloadHandler::downloadFinished, [=](int id) {
			finishFunctor(id);
			// 线程安全：减少计数器
			{
				QMutexLocker locker(&m_mutex);
				currentDownloads--;
			}
			removeWatcher(id);
			// Additional handling if needed
			processDownloads();
			});

	}

	void processDownloads();

	void setMaxDownloads(int count) { maxConcurrentDownloads = count; };

	void stopAll();

	void stop(int id);

	void resume();

	void remove(int id);
	

signals:
	void downloadStart(int id);
	void downloadFinished(int id);
	void downloadProgress(int id, qint64 bytesReceived, qint64 bytesTotal);
	void downloadError(int id, const QString &errorString);

public slots:
	void startDownload(int id, const QString &url, const QString &filePath);

protected:
	int download(int id, const QString &url, const QString &filePath);
	bool avaliable();
	bool saveFile(QNetworkReply * reply, QString filepath);
	void removeWatcher(int id);
	
	// 大文件分片下载
	bool checkRangeSupport(const QUrl &url, qint64 &fileSize);
	QPair<int, QByteArray> downloadChunk(int chunkIndex, const QUrl &url, qint64 start, qint64 end);
	int downloadLargeFile(int id, const QUrl &url, const QString &filePath, qint64 fileSize);

private:


	int maxConcurrentDownloads;
	int currentDownloads;
	QQueue<DownloadInfo> downloadQueue;
	QList<int> m_queueIDs;
	bool m_stop;
	QMap<int, QFutureWatcher<int>*> m_watchers;
	
	// 线程安全保护
	QMutex m_mutex;


};

