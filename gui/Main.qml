pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import Dupes

ApplicationWindow {
    id: window

    width: 1100
    height: 720
    minimumWidth: 720
    minimumHeight: 400
    visible: true

    ScanViewModel {
        id: scan
    }

    FolderDialog {
        id: folderDialog
        title: qsTr("Choose a folder to scan")
        onAccepted: scan.setFolderUrl(selectedFolder)
    }

    Dialog {
        id: confirmDialog

        anchors.centerIn: parent
        width: 460
        modal: true
        title: qsTr("Move the selected files to the Recycle Bin?")
        onAccepted: scan.recycle()
        onOpened: cancelButton.forceActiveFocus() // so Enter alone does nothing

        contentItem: Label {
            wrapMode: Text.Wrap
            text: scan.selectionText + qsTr(". In every group at least one copy stays. "
                + "You can restore the files from the Recycle Bin until it is emptied.")
        }
        footer: DialogButtonBox {
            Button {
                text: qsTr("Move to Recycle Bin")
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
            Button {
                id: cancelButton
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 12

        RowLayout {
            spacing: 8

            TextField {
                Layout.fillWidth: true
                placeholderText: qsTr("Folder to scan")
                Accessible.name: placeholderText
                text: scan.folder
                enabled: !scan.busy
                focus: true
                onTextChanged: scan.folder = text
                onAccepted: scan.start()
            }
            Button {
                text: qsTr("Browse...")
                enabled: !scan.busy
                onClicked: folderDialog.open()
            }
            Label {
                Layout.leftMargin: 8
                text: qsTr("Smallest file")
            }
            ComboBox {
                Accessible.name: qsTr("Smallest file")
                enabled: !scan.busy
                textRole: "text"
                valueRole: "bytes"
                model: [
                    { text: qsTr("Any size"), bytes: 1 },
                    { text: qsTr("100 KB"), bytes: 100 * 1024 },
                    { text: qsTr("1 MB"), bytes: 1024 * 1024 },
                    { text: qsTr("10 MB"), bytes: 10 * 1024 * 1024 },
                    { text: qsTr("100 MB"), bytes: 100 * 1024 * 1024 }
                ]
                Component.onCompleted: currentIndex = indexOfValue(scan.minSize)
                onActivated: scan.minSize = currentValue
            }
            // Two buttons rather than one that changes: a second click must never
            // stop what the first one started.
            Button {
                text: qsTr("Scan")
                highlighted: true
                enabled: scan.canStart
                onClicked: scan.start()
            }
            Button {
                text: qsTr("Stop")
                enabled: scan.busy && !scan.cancelling
                onClicked: scan.cancel()
            }
        }

        Label {
            Layout.fillWidth: true
            text: scan.statusText
            wrapMode: Text.Wrap
        }
        ProgressBar {
            Layout.fillWidth: true
            opacity: scan.busy ? 1 : 0 // keeps its place, so the list does not jump
            indeterminate: scan.busy && !scan.progressKnown
            value: scan.progress
        }
        Label {
            Layout.fillWidth: true
            visible: text !== ""
            text: scan.notice
            color: "#ff99a4"
            wrapMode: Text.Wrap
        }

        RowLayout {
            spacing: 8

            Button {
                text: qsTr("Select all but newest")
                enabled: scan.canSelect
                onClicked: scan.selectAllButNewest()
            }
            Button {
                text: qsTr("Select all but oldest")
                enabled: scan.canSelect
                onClicked: scan.selectAllButOldest()
            }
            Button {
                text: qsTr("Clear selection")
                enabled: scan.canRecycle
                onClicked: scan.clearSelection()
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignRight
                text: scan.selectionText
                elide: Text.ElideRight
            }
            Button {
                text: qsTr("Move to Recycle Bin...")
                enabled: scan.canRecycle
                onClicked: confirmDialog.open()
            }
        }

        ListView {
            id: list

            property real savedY: 0

            Layout.fillWidth: true
            Layout.fillHeight: true
            Accessible.name: qsTr("Duplicate files")
            clip: true
            model: scan.results
            // Not reuseItems: recycled rows disappear for screen readers (Qt 6.11.1).
            boundsBehavior: Flickable.StopAtBounds
            highlightMoveDuration: 0
            activeFocusOnTab: true
            Keys.onReturnPressed: scan.reveal(currentIndex)
            Keys.onEnterPressed: scan.reveal(currentIndex)
            ScrollBar.vertical: ScrollBar {}

            delegate: ResultRow {
                width: ListView.view.width
                onClicked: {
                    list.currentIndex = index
                    list.forceActiveFocus()
                }
                onRevealRequested: scan.reveal(index)
                onToggleRequested: scan.toggleSelected(index)
                selectable: !scan.busy
            }

            // Recycling resets the model, but should not send the user to the top.
            Connections {
                target: scan.results
                function onModelAboutToBeReset() { list.savedY = list.contentY }
                function onModelReset() {
                    list.contentY = Math.max(0, Math.min(list.savedY, list.count * 36 - list.height))
                }
            }
        }
    }
}
