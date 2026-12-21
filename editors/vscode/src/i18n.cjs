const fs = require("node:fs");
const path = require("node:path");

const l10nDir = path.resolve(__dirname, "..", "l10n");
let enBundle = {};
let koBundle = {};
try {
  enBundle = JSON.parse(fs.readFileSync(path.join(l10nDir, "bundle.l10n.json"), "utf8"));
} catch {}
try {
  koBundle = JSON.parse(fs.readFileSync(path.join(l10nDir, "bundle.l10n.ko.json"), "utf8"));
} catch {}

function activeLocale() {
  const override = process.env.SALUS_LOCALE;
  if (override && override.trim()) return override.trim().toLowerCase();
  const nls = process.env.VSCODE_NLS_CONFIG;
  if (nls) {
    try {
      const parsed = JSON.parse(nls);
      if (typeof parsed.locale === "string" && parsed.locale) return parsed.locale.toLowerCase();
    } catch {}
  }
  try {
    const vscode = require("vscode");
    if (typeof vscode?.env?.language === "string" && vscode.env.language) {
      return vscode.env.language.toLowerCase();
    }
  } catch {}
  return "en";
}

function formatTemplate(template, args) {
  if (!args || !args.length) return template;
  return template.replace(/\{(\d+)\}/g, (match, idx) => {
    const n = Number(idx);
    return n >= 0 && n < args.length && args[n] !== undefined ? String(args[n]) : match;
  });
}

function t(key, ...args) {
  if (!process.env.SALUS_LOCALE) {
    try {
      const vscode = require("vscode");
      if (typeof vscode?.l10n?.t === "function") {
        const english = Object.prototype.hasOwnProperty.call(enBundle, key) ? enBundle[key] : key;
        return vscode.l10n.t(english, ...args);
      }
    } catch {}
  }
  const locale = activeLocale();
  const bundle = locale.startsWith("ko") ? koBundle : enBundle;
  const template = Object.prototype.hasOwnProperty.call(bundle, key)
    ? bundle[key]
    : (Object.prototype.hasOwnProperty.call(enBundle, key) ? enBundle[key] : key);
  return formatTemplate(template, args);
}

module.exports = { t, activeLocale, enBundle, koBundle };
