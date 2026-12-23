#pragma once

#include <QCoreApplication>
#include <QString>

namespace icv6_linux {

// Installs the appropriate translator on QCoreApplication for `langCode`:
//   "auto"  -> follows system QLocale (zh* -> zh_CN, otherwise English)
//   "en"    -> English (built-in source strings)
//   "zh_CN" -> Simplified Chinese (built-in translator + optional external .qm)
// Returns the effective resolved language ("en" or "zh_CN").
QString installAppLanguage(const QString &langCode);

// Returns currently active resolved language ("en" or "zh_CN").
QString activeAppLanguage();

// Convenience helper routed through QCoreApplication::translate("icv6", text)
inline QString trText(const char *sourceText) {
    return QCoreApplication::translate("icv6", sourceText);
}

} // namespace icv6_linux
