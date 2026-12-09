#include <algorithm>
#include <cmath>
#include <cstring>

#include <QHeaderView>
#include <QFileDialog>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QtConcurrent/QtConcurrentRun>
#include <QFutureWatcher>
#include <QUrl>
#include <QAudioOutput>
#include <QtEndian>

#include "WaveformData.h"
#include "MediaWidget.h"
#include "CustomTableWidget.h"

#include "Song.h"
#include "Track.h"
#include "SampleTrack.h"
#include "PatternStore.h"
#include "InstrumentTrack.h"
#include "Instrument.h"

#include "SamplePlayHandle.h"

namespace lmms::gui
{

struct WavFileData {
    quint16 audioFormat = 0;
    quint16 channels = 0;
    quint16 bitsPerSample = 0;
    quint16 blockAlign = 0;
    quint32 sampleRate = 0;
    qint64 dataSize = 0;
    QByteArray pcmData;

    qint64 frameCount() const {
        return blockAlign == 0 ? 0 : dataSize / blockAlign;
    }
};

static quint16 readLittleEndian16(const char* data) {
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(data));
}

static quint32 readLittleEndian32(const char* data) {
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(data));
}

static bool readWavFile(const QString& filePath, WavFileData& wav, bool loadSamples) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return false;

    const QByteArray riffHeader = file.read(12);
    if (riffHeader.size() != 12 || qstrncmp(riffHeader.constData(), "RIFF", 4) != 0 ||
        qstrncmp(riffHeader.constData() + 8, "WAVE", 4) != 0) {
        return false;
    }

    const qint64 riffEnd = std::min<qint64>(file.size(), 8LL + readLittleEndian32(riffHeader.constData() + 4));
    qint64 position = 12;
    qint64 dataOffset = -1;
    bool foundFormat = false;

    while (position + 8 <= riffEnd) {
        if (!file.seek(position)) return false;
        const QByteArray chunkHeader = file.read(8);
        if (chunkHeader.size() != 8) return false;

        const quint32 chunkSize = readLittleEndian32(chunkHeader.constData() + 4);
        const qint64 chunkDataOffset = position + 8;
        if (chunkSize > riffEnd - chunkDataOffset) return false;

        if (qstrncmp(chunkHeader.constData(), "fmt ", 4) == 0) {
            if (chunkSize < 16) return false;
            const QByteArray format = file.read(std::min<qint64>(chunkSize, 40));
            if (format.size() < 16) return false;

            wav.audioFormat = readLittleEndian16(format.constData());
            wav.channels = readLittleEndian16(format.constData() + 2);
            wav.sampleRate = readLittleEndian32(format.constData() + 4);
            wav.blockAlign = readLittleEndian16(format.constData() + 12);
            wav.bitsPerSample = readLittleEndian16(format.constData() + 14);

            if (wav.audioFormat == 0xfffe) { // WAVE_FORMAT_EXTENSIBLE
                static constexpr uchar guidTail[] = { 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
                if (chunkSize < 40 || format.size() < 40 ||
                    std::memcmp(format.constData() + 28, guidTail, sizeof(guidTail)) != 0) {
                    return false;
                }
                const quint16 validBits = readLittleEndian16(format.constData() + 18);
                if (validBits != 0 && validBits != wav.bitsPerSample) return false;
                const quint32 subFormat = readLittleEndian32(format.constData() + 24);
                if (subFormat != 1 && subFormat != 3) return false;
                wav.audioFormat = static_cast<quint16>(subFormat);
            }
            foundFormat = true;
        } else if (qstrncmp(chunkHeader.constData(), "data", 4) == 0 && dataOffset < 0) {
            dataOffset = chunkDataOffset;
            wav.dataSize = chunkSize;
        }

        position = chunkDataOffset + chunkSize + (chunkSize & 1U);
    }

    if (!foundFormat || dataOffset < 0 || wav.channels == 0 || wav.sampleRate == 0 ||
        wav.blockAlign == 0 || wav.dataSize == 0) {
        return false;
    }

    const int bytesPerSample = (wav.bitsPerSample + 7) / 8;
    const bool pcmFormat = wav.audioFormat == 1 &&
        (wav.bitsPerSample == 8 || wav.bitsPerSample == 16 || wav.bitsPerSample == 24 || wav.bitsPerSample == 32);
    const bool floatFormat = wav.audioFormat == 3 && (wav.bitsPerSample == 32 || wav.bitsPerSample == 64);
    if ((!pcmFormat && !floatFormat) || wav.blockAlign < wav.channels * bytesPerSample) return false;

    if (loadSamples) {
        if (!file.seek(dataOffset)) return false;
        wav.pcmData = file.read(wav.dataSize);
        if (wav.pcmData.size() != wav.dataSize) return false;
    }
    return wav.frameCount() > 0;
}

static float decodeWavSample(const uchar* sample, quint16 audioFormat, quint16 bitsPerSample) {
    if (audioFormat == 3 && bitsPerSample == 32) {
        const quint32 bits = qFromLittleEndian<quint32>(sample);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    if (audioFormat == 3 && bitsPerSample == 64) {
        const quint64 bits = qFromLittleEndian<quint64>(sample);
        double value;
        std::memcpy(&value, &bits, sizeof(value));
        return static_cast<float>(value);
    }
    if (bitsPerSample == 8) return (static_cast<int>(sample[0]) - 128) / 128.0f;
    if (bitsPerSample == 16) {
        qint32 value = qFromLittleEndian<quint16>(sample);
        if (value & 0x8000) value -= 0x10000;
        return value / 32768.0f;
    }
    if (bitsPerSample == 24) {
        qint32 value = static_cast<qint32>(sample[0]) |
            (static_cast<qint32>(sample[1]) << 8) |
            (static_cast<qint32>(sample[2]) << 16);
        if (value & 0x800000) value |= static_cast<qint32>(0xff000000);
        return value / 8388608.0f;
    }
    if (bitsPerSample == 32) {
        qint64 value = qFromLittleEndian<quint32>(sample);
        if (value & 0x80000000LL) value -= 0x100000000LL;
        return static_cast<float>(value / 2147483648.0);
    }
    return 0.0f;
}

static WaveformData processAudioFileOffThread(const QString& filePath, const QString& fileName, int targetColumns) {
    WaveformData result;
    result.fileName = fileName;

    WavFileData wav;
    if (!readWavFile(filePath, wav, true)) return result;

    const qint64 totalFrames = wav.frameCount();
    result.durationMs = totalFrames * 1000 / wav.sampleRate;
    const int columns = static_cast<int>(std::min<qint64>(std::max(1, targetColumns), totalFrames));
    result.minMaxPeaks.resize(columns);

    const uchar* rawData = reinterpret_cast<const uchar*>(wav.pcmData.constData());
    const int bytesPerSample = (wav.bitsPerSample + 7) / 8;
    for (int col = 0; col < columns; ++col) {
        const qint64 startFrame = static_cast<qint64>(col) * totalFrames / columns;
        const qint64 endFrame = std::max(startFrame + 1, static_cast<qint64>(col + 1) * totalFrames / columns);
        float minValue = 1.0f;
        float maxValue = -1.0f;

        for (qint64 frame = startFrame; frame < endFrame; ++frame) {
            const uchar* frameData = rawData + frame * wav.blockAlign;
            for (quint16 channel = 0; channel < wav.channels; ++channel) {
                float value = decodeWavSample(frameData + channel * bytesPerSample, wav.audioFormat, wav.bitsPerSample);
                if (!std::isfinite(value)) value = 0.0f;
                value = std::clamp(value, -1.0f, 1.0f);
                minValue = std::min(minValue, value);
                maxValue = std::max(maxValue, value);
            }
        }
        result.minMaxPeaks[col] = qMakePair(minValue, maxValue);
    }

    result.isValid = true;
    return result;
}


MediaWidget::MediaWidget(QWidget* parent):
    lastSelectedFolderPath(QDir::homePath()),
    currentSortColumn(-1),
    currentSortOrder(Qt::AscendingOrder),
    waveformRequestId(0) {
    
    mediaPlayer = new QMediaPlayer(this);
    audioOutput = new QAudioOutput(this);
    audioOutput->setVolume(1.0);
    mediaPlayer->setAudioOutput(audioOutput);

    setupUI();
    this->waveformWidget->setImportCallback([this](auto... args) {
        this->callback2(args...);
    });
}

void MediaWidget::setupUI() {
    setFixedSize(800, 600);
    setWindowTitle("Samples Scanner (rev2)");

    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    waveformWidget = new WaveformWidget(this);

    connect(waveformWidget, &WaveformWidget::doubleClicked, this, &MediaWidget::openSamplesFolderAndScan);
    connect(waveformWidget, &WaveformWidget::openFolderRequested, this, &MediaWidget::openSamplesFolderAndScan);
    connect(waveformWidget, &WaveformWidget::playSoundRequested, this, &MediaWidget::playSelectedSample);

    // waveformWidget->setImportCallback([this](const QString& fileName) {
    //     QMessageBox::information(this, "Sample Imported", QString("Successfully imported sample file:\n%1").arg(fileName));
    // });

    tableWidget = new CustomTableWidget(this);
    tableWidget->setColumnCount(6);

    baseHeaders = QStringList{ "File Name", "Size (KB)", "Sample Rate", "Channels", "Bits/Sample", "Duration (ms)" };
    tableWidget->setHorizontalHeaderLabels(baseHeaders);

    tableWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
    tableWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    tableWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tableWidget->setAlternatingRowColors(true);
    tableWidget->verticalHeader()->setVisible(false);
    tableWidget->setSortingEnabled(false);

    tableWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);

    tableWidget->setStyleSheet(
        "QTableWidget {"
        "    background-color: #121212;"
        "    alternate-background-color: #1a1a1a;"
        "    color: #e0e0e0;"
        "    gridline-color: #2c2c2c;"
        "    selection-background-color: #0d47a1;"
        "    selection-color: #ffffff;"
        "    border: none;"
        "}"
        "QHeaderView::section {"
        "    background-color: #1f1f1f;"
        "    color: #ffffff;"
        "    padding: 10px;"
        "    border: 0px solid #2c2c2c;"
        "    font-weight: bold;"
        "}"
        "QTableView::item {"
        "    padding: 10px;"
        "}"
    );

    connect(tableWidget, &QTableWidget::cellClicked, this, &MediaWidget::onRowClicked);
    connect(tableWidget, &QTableWidget::cellDoubleClicked, this, &MediaWidget::onRowDoubleClicked);
    connect(tableWidget, &CustomTableWidget::rowActivatedByKeyboard, this, &MediaWidget::onRowSelected);
    connect(tableWidget, &CustomTableWidget::enterPressedOnRow, this, &MediaWidget::onEnterPressed);
    connect(tableWidget, &CustomTableWidget::escapePressed, this, &QWidget::close);
    connect(tableWidget->horizontalHeader(), &QHeaderView::sectionClicked, this, &MediaWidget::handleHeaderClicked);

    f5Shortcut = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(f5Shortcut, &QShortcut::activated, this, &MediaWidget::openSamplesFolderAndScan);

    connect(waveformWidget, &WaveformWidget::filterTextChanged, this, [this](const QString& filterText) {
        currentNameFilter = filterText;
        applyRowFilters();
    });
    connect(waveformWidget, &WaveformWidget::filterOptionsChanged, this,
        [this](bool durationOverFiveSeconds, bool sizeOverFiveHundredKb) {
            durationFilterEnabled = durationOverFiveSeconds;
            sizeFilterEnabled = sizeOverFiveHundredKb;
            applyRowFilters();
        });

    mainLayout->addWidget(waveformWidget, 2);
    mainLayout->addWidget(tableWidget, 4);
}

void MediaWidget::openSamplesFolderAndScan() {
    QString folderPath = QFileDialog::getExistingDirectory(this, "Select Samples Folder", lastSelectedFolderPath);
    if (!folderPath.isEmpty()) {
        ++waveformRequestId;
        lastSelectedFolderPath = folderPath;
        currentSelectedFilePath.clear();
        currentSortColumn = -1;
        currentSortOrder = Qt::AscendingOrder;
        tableWidget->setHorizontalHeaderLabels(baseHeaders);
        waveformWidget->clear();
        scanWavDirectory(folderPath);
    }
}

void MediaWidget::playSelectedSample() {
    if (!currentSelectedFilePath.isEmpty()) {
        mediaPlayer->setSource(QUrl::fromLocalFile(currentSelectedFilePath));
        mediaPlayer->play();
    }
}

bool MediaWidget::parseWavHeader(const QString& filePath, qint64& fileSizeKB, quint32& sampleRate, quint16& channels, quint16& bitsPerSample, qint64& durationMs) {
    WavFileData wav;
    if (!readWavFile(filePath, wav, false)) return false;

    fileSizeKB = QFileInfo(filePath).size() / 1024;
    sampleRate = wav.sampleRate;
    channels = wav.channels;
    bitsPerSample = wav.bitsPerSample;
    durationMs = wav.frameCount() * 1000 / wav.sampleRate;
    return true;
}

void MediaWidget::scanWavDirectory(const QString& folderPath) {
    QDir dir(folderPath);
    QStringList wavFiles = dir.entryList(QStringList() << "*.wav", QDir::Files);

    tableWidget->setRowCount(0);

    for (int i = 0; i < wavFiles.size(); ++i) {
        QString fullPath = dir.absoluteFilePath(wavFiles[i]);
        qint64 sizeKB = 0;
        quint32 rate = 0;
        quint16 chans = 0, bits = 0;
        qint64 duration = 0;

        if (parseWavHeader(fullPath, sizeKB, rate, chans, bits, duration)) {
            const int row = tableWidget->rowCount();
            tableWidget->insertRow(row);
            tableWidget->setItem(row, 0, new QTableWidgetItem(wavFiles[i]));

            auto* sizeItem = new QTableWidgetItem();
            sizeItem->setData(Qt::DisplayRole, sizeKB);
            sizeItem->setData(Qt::UserRole, QFileInfo(fullPath).size());
            tableWidget->setItem(row, 1, sizeItem);

            auto* rateItem = new QTableWidgetItem();
            rateItem->setData(Qt::DisplayRole, rate);
            tableWidget->setItem(row, 2, rateItem);

            auto* chansItem = new QTableWidgetItem();
            chansItem->setData(Qt::DisplayRole, chans);
            tableWidget->setItem(row, 3, chansItem);

            auto* bitsItem = new QTableWidgetItem();
            bitsItem->setData(Qt::DisplayRole, bits);
            tableWidget->setItem(row, 4, bitsItem);

            auto* durationItem = new QTableWidgetItem();
            durationItem->setData(Qt::DisplayRole, duration);
            tableWidget->setItem(row, 5, durationItem);
        }
    }

    // Automatically select and render waveform for the first row if valid files were loaded
    if (tableWidget->rowCount() > 0) {
        tableWidget->selectRow(0);
        onRowSelected(0);
    }
}

void MediaWidget::applyRowFilters() {
    for (int row = 0; row < tableWidget->rowCount(); ++row) {
        const QTableWidgetItem* nameItem = tableWidget->item(row, 0);
        const QTableWidgetItem* sizeItem = tableWidget->item(row, 1);
        const QTableWidgetItem* durationItem = tableWidget->item(row, 5);
        bool matches = nameItem && nameItem->text().contains(currentNameFilter, Qt::CaseInsensitive);
        if (durationFilterEnabled) {
            matches = matches && durationItem && durationItem->data(Qt::DisplayRole).toLongLong() >= 5000;
        }
        if (sizeFilterEnabled) {
            matches = matches && sizeItem && sizeItem->data(Qt::UserRole).toLongLong() > 500LL * 1024;
        }
        tableWidget->setRowHidden(row, !matches);
    }
}

void MediaWidget::handleHeaderClicked(int logicalIndex) {
    if (currentSortColumn == logicalIndex) {
        currentSortOrder = (currentSortOrder == Qt::AscendingOrder) ? Qt::DescendingOrder : Qt::AscendingOrder;
    } else {
        currentSortColumn = logicalIndex;
        currentSortOrder = Qt::AscendingOrder;
    }

    tableWidget->sortItems(currentSortColumn, currentSortOrder);

    QStringList updatedHeaders = baseHeaders;
    for (int i = 0; i < updatedHeaders.size(); ++i) {
        if (i == currentSortColumn) {
            QString arrow = (currentSortOrder == Qt::AscendingOrder) ? " ▲" : " ▼";
            updatedHeaders[i] += arrow;
        }
    }
    tableWidget->setHorizontalHeaderLabels(updatedHeaders);
}

void MediaWidget::onRowClicked(int row, int /*column*/) {
    onRowSelected(row);
}

void MediaWidget::onRowDoubleClicked(int row, int /*column*/) {
    QTableWidgetItem* item = tableWidget->item(row, 0);
    if (!item || lastSelectedFolderPath.isEmpty()) return;

    QString fullPath = QDir(lastSelectedFolderPath).filePath(item->text());

    QMessageBox::information(this, "Sample Alert", QString("Selected Sample Full Path:\n%1").arg(fullPath));
}

void MediaWidget::onRowSelected(int row) {
    const quint64 requestId = ++waveformRequestId;
    if (mediaPlayer) {
        mediaPlayer->stop();
    }

    waveformWidget->setWaveformData(WaveformData{});
    QTableWidgetItem* item = tableWidget->item(row, 0);
    if (!item || lastSelectedFolderPath.isEmpty()) return;

    QString fileName = item->text();
    const QString filePath = QDir(lastSelectedFolderPath).filePath(fileName);
    currentSelectedFilePath = filePath;

    int targetCanvasWidth = waveformWidget->width();

    QFuture<WaveformData> future = QtConcurrent::run([filePath, fileName, targetCanvasWidth]() {
        return processAudioFileOffThread(filePath, fileName, targetCanvasWidth);
    });

    QFutureWatcher<WaveformData>* watcher = new QFutureWatcher<WaveformData>(this);
    connect(watcher, &QFutureWatcher<WaveformData>::finished, this, [this, watcher, requestId]() {
        if (requestId == waveformRequestId) {
            const WaveformData data = watcher->result();
            waveformWidget->setWaveformData(data);
            if (data.isValid) {
                playSelectedSample();
            }
        }
        watcher->deleteLater();
    });

    watcher->setFuture(future);
}

void MediaWidget::onEnterPressed(int row) {
    QTableWidgetItem* item = tableWidget->item(row, 0);
    if (!item) return;
    onRowDoubleClicked(row, 0);
}

/**
 * Add to beat pattern editor
 */
void MediaWidget::callback2(QString sample)
{
    QString src = QString("%1/%2").arg(lastSelectedFolderPath).arg(sample);
    //QMessageBox::information(nullptr, "Sample Imported", src);
    
    PatternStore* ps = Engine::patternStore();

    QString afp = "audiofileprocessor";
    InstrumentTrack* innerTrack = new InstrumentTrack(ps);
    innerTrack->loadInstrument(afp);
    innerTrack->setName(QFileInfo(src).baseName());

    QDomDocument preset;
    QDomElement element = preset.createElement(afp);
    element.setAttribute("src", src);
    innerTrack->instrument()->restoreState(element);

    ps->trackUpdated();
}

}
