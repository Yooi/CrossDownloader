#include "stdafx.h"
#include "ResourceTableWidget.h"
#include <QSqlRecord>
#include <QSqlField> 
#include <QtConcurrent>
#include <QFileIconProvider>
#include <QKeyEvent>
#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

ResourceTableWidget::ResourceTableWidget(QWidget *parent)
	:QTableWidget(parent)
	, m_menu(new QMenu(this))
	, m_page(1)
	, m_db(nullptr)
	, m_menuType(Menu::None)
	, m_infinityScroll(true)
{
	// 启用 Excel 风格的多选模式
	setSelectionBehavior(QAbstractItemView::SelectRows);
	setSelectionMode(QAbstractItemView::ExtendedSelection);
	// 启用焦点和键盘交互
	setFocusPolicy(Qt::StrongFocus);
	setTabKeyNavigation(true);
	//remove click border of the cell
	setItemDelegate(new NoFocusDelegate());
	//setColumnWidth(0, 30);
	horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);

	//TMP: get file icon for all, temp approach here
	m_videoIcon = Utils::getLocalFileIcon("mp4");

	connect(this, &QTableView::customContextMenuRequested, [=](QPoint pos) {
		if (m_menuType == Menu::None) {
			return;
		}
		QModelIndex index = indexAt(pos);
		m_menu->clear();
		
		if (index.isValid()) {
			QTableWidgetItem *item = this->itemAt(pos);
			buildMenu(item->row());
			m_menu->exec(QCursor::pos());
		}
		});

	connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &ResourceTableWidget::handleScroll);

}

ResourceTableWidget::~ResourceTableWidget()
{
}

void ResourceTableWidget::selectAllRows(bool checked)
{
	// 遍历所有行，设置 checkbox 状态
	for (int row = 0; row < rowCount(); ++row) {
		QTableWidgetItem* checkboxItem = item(row, 0);
		if (checkboxItem && (checkboxItem->flags() & Qt::ItemIsUserCheckable)) {
			checkboxItem->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
		}
	}
}

void ResourceTableWidget::buildMenu(int row)
{
	int id = item(row, 0)->data(Qt::UserRole).toInt();
	qDebug() << "ResourceTableWidget::buildMenu" << row << id;

	QList<int> selectedIds = getSelectedIds();
	int selectedCount = selectedIds.size();
	
	// 如果有多选，显示批量操作菜单
	if (selectedCount > 1) {
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/download.png"), 
			QStringLiteral("批量下载 (%1)").arg(selectedCount), [=]() {
			emit batchStart(selectedIds);
		});
		
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/video.png"), 
			QStringLiteral("批量播放 (%1)").arg(selectedCount), [=]() {
			emit batchPlay(selectedIds);
		});
		
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/delete.png"), 
			QStringLiteral("批量删除 (%1)").arg(selectedCount), [=]() {
			emit batchRemove(selectedIds);
		});
		return;
	}

	// 单选菜单
	QJsonObject rowInfo = getRowInfo(row);
	QStringList tags = Utils::extractHashtags(item(row, 0)->text());
	if (rowInfo["status"].toInt() == 2) {
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/video.png"), QStringLiteral("播放"), [=]() {
			// 使用 ShellExecute 打开文件，确保能找到关联的播放软件
			QString filePath = QDir::toNativeSeparators(rowInfo["filepath"].toString());
			#ifdef Q_OS_WIN
				ShellExecuteW(NULL, L"open", reinterpret_cast<const wchar_t*>(filePath.utf16()), NULL, NULL, SW_SHOW);
			#else
				QDesktopServices::openUrl(QUrl::fromLocalFile(rowInfo["filepath"].toString()));
			#endif
			});

		m_menu->addAction(QIcon(":/CrossDownloader/Resources/folder-open.png"), QStringLiteral("打开文件夹"), [=]() {
			QStringList args;
			args << "/select," << QDir::toNativeSeparators(rowInfo["filepath"].toString());

			QProcess::startDetached("explorer", args);
			});
	}
	else {
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/download.png"), QStringLiteral("开始"), [=]() {
			emit start(id);
			});
	}
	//qDebug() << tags << item(row, 0)->text();

	m_menu->addAction(QIcon(":/CrossDownloader/Resources/delete.png"), QStringLiteral("删除"), [=]() {
		// 先停止下载任务，避免崩溃
		emit remove(id);
		// 然后删除行和数据库记录
		removeRow(row);
		m_db->removeResource(QString::number(id));
		});
	m_menu->addSeparator();
	if (!rowInfo["nickname"].toString().isEmpty()) {
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/download.png"), QStringLiteral("发布者 %1").arg(rowInfo["nickname"].toString()), [=]() {
			emit openResource(id, APIType::USER, rowInfo["nickname"].toString());
			});
		m_menu->addAction(QIcon(":/CrossDownloader/Resources/download.png"), QStringLiteral("下载评论"), [=]() {
			emit openResource(id, APIType::COMMENT);
			});
	}
	m_menu->addAction(QIcon(":/CrossDownloader/Resources/link.png"), QStringLiteral("访问原页面"), [=]() {
		QDesktopServices::openUrl(QUrl(rowInfo["pageurl"].toString()));
		});
	if (tags.length() > 0 && !rowInfo["vid"].toString().isEmpty()) {
		m_menu->addSeparator();
		foreach(auto tag, tags) {
			m_menu->addAction(QIcon(":/CrossDownloader/Resources/search.png"), QStringLiteral("搜索 #%1").arg(tag), [=]() {
				qDebug() << "Menu Action search" << tag;
				emit openResource(id, APIType::SEARCH, tag);
				});
		}
	}

}

void ResourceTableWidget::addRow(const QString &name, const QString &value, const QJsonObject& data)
{
	int row = rowCount();
	insertRow(row);
	QString type = data["type"].toString();

	// 第 0 列：checkbox
	QTableWidgetItem *checkboxItem = new CustomTableWidgetItem("", true);
	checkboxItem->setData(Qt::UserRole, data);
	setItem(row, 0, checkboxItem);
	
	// 第 1 列：名称/描述（带图标）
	QIcon icon = m_videoIcon;
	if (type != "mp4") {
		icon = Utils::getLocalFileIcon("jpg");
	}
	QTableWidgetItem *nameItem = new QTableWidgetItem(icon, name);
	setItem(row, 1, nameItem);
	
	// 第 2 列：分辨率
	setItem(row, 2, new QTableWidgetItem(value));
}

/*
the reason for return QTableWidgetItem*
because the pos of items will be changed, so you can use QTableWidgetItem*
pointer the determine the absoluate pos of the item in the table
*/
QTableWidgetItem* ResourceTableWidget::prepand(const QJsonObject& data)
{
	insertRow(0);
	QTableWidgetItem* item = new QTableWidgetItem(getStatusIcon(data["status"].toInt(), data["type"].toString(), data["filepath"].toString()), data["subject"].toString());
	item->setData(Qt::UserRole, data["id"].toInt());

	setItem(0, 0, item);
	setItem(0, 1, new CustomTableWidgetItem(data["status"].toInt() == 2 ? "100%" : "0%"));
	setItem(0, 2, new QTableWidgetItem(Utils::humanReadableSize(data.value("size").toVariant().toLongLong())));
	setItem(0, 3, new QTableWidgetItem(data["resolution"].toString()));

	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, data["comment_count"].toInt());
	setItem(0, 4, item);
	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, data["like_count"].toInt());
	setItem(0, 5, item);
	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, data["share_count"].toInt());
	setItem(0, 6, item);

	setItem(0, 7, new QTableWidgetItem(data["create_time"].toString()));

	m_idMap.insert(data["id"].toInt(), item);

	return item;
}


QTableWidgetItem* ResourceTableWidget::append(const QSqlRecord& record)
{
	if (record.isEmpty()) {
		return nullptr;
	}
	int row = rowCount();
	insertRow(row);
	int status = record.field("status").value().toInt();
	status = status == 0 ? 3 : status;
	QString filepath = record.field("filepath").value().toString();
	QString type = record.field("type").value().toString();
	QTableWidgetItem* item = new QTableWidgetItem(getStatusIcon(status, type, filepath), record.field("subject").value().toString());
	item->setData(Qt::UserRole, record.field("id").value().toInt());
	setItem(row, 0, item);
	setItem(row, 1, new CustomTableWidgetItem(record.field("status").value().toInt() == 2 ? "100%" : "0%"));

	setItem(row, 2, new QTableWidgetItem(Utils::humanReadableSize(record.field("size").value().toLongLong())));
	setItem(row, 3, new QTableWidgetItem(record.field("resolution").value().toString()));

	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, record.field("comment_count").value().toInt());
	setItem(row, 4, item);
	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, record.field("like_count").value().toInt());
	setItem(row, 5, item);
	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, record.field("share_count").value().toInt());
	setItem(row, 6, item);

	setItem(row, 7, new QTableWidgetItem(record.field("create_time").value().toString()));

	//qDebug() << "insert map" << record.field("id").value().toInt() << row;
	m_idMap.insert(record.field("id").value().toInt(), item);

	return item;
}

QTableWidgetItem * ResourceTableWidget::addComment(const QJsonObject & data)
{
	int row = rowCount();
	insertRow(row);

	QTableWidgetItem* item = new QTableWidgetItem(QIcon(":/CrossDownloader/Resources/comment.png"), data["nickname"].toString());
	item->setData(Qt::UserRole, data["id"].toInt());
	setItem(row, 0, item);
	setItem(row, 1, new QTableWidgetItem(data["text"].toString()));

	item = new QTableWidgetItem;
	item->setData(Qt::DisplayRole, data["like"].toInt());
	setItem(row, 2, item);

	setItem(row, 3, new QTableWidgetItem(data["ip_label"].toString()));
	setItem(row, 4, new QTableWidgetItem(data["create_time"].toString()));
	return item;
}

void ResourceTableWidget::updateItemStatus(int id, int status)
{
	QTableWidgetItem* tableitem = item(getRow(id), 0);
	// 获取文件路径以获取正确的图标
	QJsonObject rowInfo = m_db->getResource(QString::number(id));
	QString filepath = rowInfo["filepath"].toString();
	QString type = rowInfo["type"].toString();
	tableitem->setIcon(getStatusIcon(status, type, filepath));
}

QIcon ResourceTableWidget::getStatusIcon(int status, QString type, QString filepath)
{
	switch (status)
	{
	case 0:
		return QIcon(":/CrossDownloader/Resources/wait.png");
	case 1:
		return QIcon(":/CrossDownloader/Resources/downloading.png");
	case 2:
		// 使用实际文件路径获取系统关联的图标
		if (!filepath.isEmpty() && QFile::exists(filepath)) {
			QFileIconProvider iconProvider;
			return iconProvider.icon(QFileInfo(filepath));
		}
		// 如果文件不存在，使用文件类型获取图标
		return Utils::getLocalFileIcon(type);
	case 3:
		return QIcon(":/CrossDownloader/Resources/stop.png");
	case -1:
		return QIcon(":/CrossDownloader/Resources/fail.png");
	default:
		return QIcon(":/CrossDownloader/Resources/video.png");
	}
}

void ResourceTableWidget::updateView()
{
	viewport()->update();
}

QJsonArray ResourceTableWidget::selectedRowData()
{
	QJsonArray list;
	
	// 遍历所有行，只返回勾选的项
	for (int row = 0; row < rowCount(); ++row) {
		QTableWidgetItem* checkboxItem = item(row, 0);
		if (checkboxItem && checkboxItem->checkState() == Qt::Checked) {
			list.append(checkboxItem->data(Qt::UserRole).toJsonObject());
		}
	}
	
	return list;
}

void ResourceTableWidget::mousePressEvent(QMouseEvent * event)
{
	if (event->button() == Qt::RightButton) {
		// Determine the item at the mouse position
		QTableWidgetItem *item = itemAt(event->pos());

		// 如果右键点击的行不在已选择的行中，才改变选择
		if (item) {
			int clickedRow = item->row();
			QList<QTableWidgetItem*> selectedItems = this->selectedItems();
			bool isRowSelected = false;
			
			// 检查点击的行是否已经被选中
			for (QTableWidgetItem* selectedItem : selectedItems) {
				if (selectedItem->row() == clickedRow) {
					isRowSelected = true;
					break;
				}
			}
			
			// 如果点击的行未被选中，则选择该行（会清除其他选择）
			if (!isRowSelected) {
				setCurrentItem(item);
				selectRow(clickedRow);
			}
		}
	}

	QTableWidget::mousePressEvent(event);
}

void ResourceTableWidget::keyPressEvent(QKeyEvent *event)
{
	// 处理 Ctrl+A 全选
	if (event->matches(QKeySequence::SelectAll)) {
		QTableWidget::selectAll();
		event->accept();
		return;
	}
	
	// 处理 Delete 键删除选中项
	if (event->key() == Qt::Key_Delete) {
		QList<int> selectedIds = getSelectedIds();
		if (!selectedIds.isEmpty()) {
			emit batchRemove(selectedIds);
		}
		event->accept();
		return;
	}
	
	// 其他键盘事件交给父类处理
	QTableWidget::keyPressEvent(event);
}

void ResourceTableWidget::loadResourceData()
{
	if (!m_db->isValid()) {
		return;
	}
	QFuture<void> future = QtConcurrent::run([=]() {
		SqlTableModel model(NULL, m_db->currentDatabase());

		model.setTable("resource");
		//ID is important, otherwise cannot do operations of this row
		//m_model->query("SELECT id, uid, username, islogin, last_open FROM accounts");
		//m_model->setSqlQuery("SELECT id, subject, description, url, cover, resolution, create_time, nickname, avatar, sec_uid, comment_count, like_count, share_count FROM resource ORDER BY id DESC ");
		QString filter = QString("1=1 ORDER BY id DESC LIMIT %1,%2").arg((m_page - 1)*PAGE_SIZE).arg(PAGE_SIZE);
		model.setFilter(filter);
		model.select();
		qDebug() << "ResourceTableWidget::loadResourceData" << model.rowCount();
		
		for (int row = 0; row < model.rowCount(); ++row) {
			append(model.record(row));
		}
		});

	future.waitForFinished();
}

void ResourceTableWidget::handleScroll(int value) {
	// Check if the user has scrolled to the bottom
	if (value == verticalScrollBar()->maximum() && m_infinityScroll) {
		// Load more data
		m_page++;
		loadResourceData();
	}
}

int ResourceTableWidget::getRow(int id)
{
	QTableWidgetItem* item = m_idMap.value(id);
	if (item) {
		return item->row();
	}
	return -1;
}

QJsonObject ResourceTableWidget::getRowInfo(int row)
{
	QTableWidgetItem* table_item = item(row, 0);
	int id = table_item->data(Qt::UserRole).toInt();
	
	return m_db->getResource(QString::number(id));
}

void ResourceTableWidget::removeRow(int row)
{
	if (row < 0 || row >= rowCount()) {
		return;
	}
	
	// 从 m_idMap 中移除该行的所有引用
	removeFromIdMap(row);
	
	// 调用基类的 removeRow
	QTableWidget::removeRow(row);
	
	// 注意：删除行后，该行之后的所有行的 row() 值会减1
	// 但 m_idMap 中存储的是 QTableWidgetItem 指针，它们的 row() 会自动更新
}

void ResourceTableWidget::removeFromIdMap(int row)
{
	// 先收集需要删除的key，避免迭代过程中修改map
	QList<int> keysToRemove;
	for (auto it = m_idMap.constBegin(); it != m_idMap.constEnd(); ++it) {
		if (it.value() && it.value()->row() == row) {
			keysToRemove.append(it.key());
		}
	}
	
	// 批量删除
	for (int key : keysToRemove) {
		m_idMap.remove(key);
	}
}

QList<int> ResourceTableWidget::getSelectedIds()
{
	QList<int> ids;
	QList<QTableWidgetItem*> items = QTableWidget::selectedItems();
	QSet<int> addedRows; // 避免重复添加同一行
	
	for (QTableWidgetItem* item : items) {
		int row = item->row();
		if (!addedRows.contains(row)) {
			addedRows.insert(row);
			QTableWidgetItem* firstItem = this->item(row, 0);
			if (firstItem) {
				int id = firstItem->data(Qt::UserRole).toInt();
				if (id > 0) {
					ids.append(id);
				}
			}
		}
	}
	
	return ids;
}

int ResourceTableWidget::getSelectedCount()
{
	return getSelectedIds().size();
}

bool ResourceTableWidget::hasSelection()
{
	return !QTableWidget::selectedItems().isEmpty();
}
