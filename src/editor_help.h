// editor_help.h — Help text for the navmesh editor: the user guide shown by
// Help > User Guide (F1), and the explanations put on each control as its
// tooltip and "What's This?" text.
#pragma once

#include <QDialog>
#include <QString>

class QTextBrowser;
class QWidget;

namespace navmesh_editor {

// Put `text` on the widget (and on its form label, when given) as tooltip and
// What's This text. `title` is shown in bold above the text.
void explain(QWidget* w, const QString& title, const QString& text, QWidget* label = nullptr);

// The user guide, as HTML with an anchor per section (see HelpDialog::show).
QString userGuideHtml();

// A non-modal window showing the user guide.
class HelpDialog : public QDialog {
    Q_OBJECT
public:
    explicit HelpDialog(QWidget* parent = nullptr);
    // Show the guide scrolled to a section: "start", "view", "colors",
    // "roles", "settings", "grid", "check", "save", "cli" or "faq".
    void showSection(const QString& anchor);

private:
    QTextBrowser* browser_ = nullptr;
};

} // namespace navmesh_editor
