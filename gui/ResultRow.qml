import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// One row of the results: either the header of a group or one of its files.
ItemDelegate {
    id: row

    required property int index
    required property bool isHeader
    required property string title
    required property string detail
    required property string name
    required property string folder
    required property string modified
    required property bool isLink
    required property bool selected
    required property bool canSelect
    required property string note
    property bool selectable: true

    signal revealRequested
    signal toggleRequested

    // The same for both kinds, so that the list knows its exact length.
    height: 36
    leftPadding: isHeader ? 12 : 20
    rightPadding: 20
    topPadding: 0
    bottomPadding: 0
    focusPolicy: Qt.NoFocus
    text: isHeader ? title + ", " + detail : folder + name // for screen readers
    onDoubleClicked: revealRequested()
    Keys.onSpacePressed: toggleRequested() // it would count as a click otherwise

    background: Rectangle {
        color: row.ListView.isCurrentItem ? Qt.alpha(row.palette.highlight, 0.35)
             : row.isHeader ? Qt.alpha(row.palette.windowText, 0.08)
             : row.hovered ? Qt.alpha(row.palette.windowText, 0.04) : "transparent"
        radius: 4
    }

    contentItem: RowLayout {
        spacing: 12

        Label {
            visible: row.isHeader
            Layout.fillWidth: true
            text: row.title
            font.bold: true
            elide: Text.ElideRight
        }
        Label {
            visible: row.isHeader
            text: row.detail
        }

        CheckBox {
            visible: !row.isHeader
            Layout.preferredWidth: 20
            padding: 0
            Accessible.name: qsTr("Select %1").arg(row.folder + row.name)
            focusPolicy: Qt.NoFocus // the row handles the space bar
            enabled: row.canSelect && row.selectable
            checked: row.selected
            // Not onClicked: screen readers toggle the box without a click. The
            // model has the last word, so follow it again afterwards.
            onCheckedChanged: {
                if (checked === row.selected) return
                row.toggleRequested()
                checked = Qt.binding(() => row.selected)
            }
        }
        Label {
            visible: !row.isHeader
            Layout.preferredWidth: row.width * 0.3
            text: row.name
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
        }
        Label {
            visible: !row.isHeader
            Layout.fillWidth: true
            text: row.folder
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
            opacity: 0.7
        }
        Label {
            visible: row.isLink
            text: qsTr("Hard link of the file above")
            opacity: 0.7
        }
        Label {
            visible: row.note !== ""
            text: row.note
            opacity: 0.7
        }
        Label {
            visible: !row.isHeader
            text: row.modified
            opacity: 0.7
        }
        Button {
            visible: !row.isHeader
            Layout.preferredHeight: 28
            opacity: row.hovered || row.ListView.isCurrentItem ? 1 : 0
            flat: true
            focusPolicy: Qt.NoFocus
            text: qsTr("Show in folder")
            onClicked: row.revealRequested()
        }
    }
}
