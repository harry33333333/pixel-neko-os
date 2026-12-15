/* Neko Browse v3 runtime shim: intl.js
 * Minimal Intl implementation (original, MIT) for zh-CN / en-US:
 * DateTimeFormat, NumberFormat, Collator, PluralRules, getCanonicalLocales.
 * Not a full ECMA-402 implementation; it exists so feature detection passes
 * and common formatting calls on Chinese sites return sensible values.
 */
(function () {
  'use strict';
  var g = globalThis;
  var I = g.Intl || (g.Intl = {});

  function firstLocale(locales) {
    if (typeof locales === 'string' && locales) return locales;
    if (locales && typeof locales === 'object' && locales.length) {
      for (var i = 0; i < locales.length; i++) if (typeof locales[i] === 'string') return locales[i];
    }
    return 'en-US';
  }
  function normLocale(locales) { return firstLocale(locales).replace(/_/g, '-'); }
  function isZh(locale) { return /^zh/i.test(locale); }

  function canonicalize(tag) {
    try {
      var p = String(tag).replace(/_/g, '-').split('-');
      var out = [p[0].toLowerCase()];
      for (var i = 1; i < p.length; i++) {
        if (p[i].length === 1) out.push(p[i].toUpperCase());
        else if (p[i].length === 4) out.push(p[i][0].toUpperCase() + p[i].slice(1).toLowerCase());
        else if (p[i].length === 2) out.push(p[i].toUpperCase());
        else out.push(p[i].toLowerCase());
      }
      return out.join('-');
    } catch (e) { throw new RangeError('Invalid language tag: ' + tag); }
  }

  if (typeof I.getCanonicalLocales !== 'function') {
    I.getCanonicalLocales = function (locales) {
      var list = [];
      if (typeof locales === 'string') list = [locales];
      else if (locales && typeof locales === 'object' && locales.length) list = Array.prototype.slice.call(locales);
      return list.map(canonicalize);
    };
  }

  function opt(options, name, def) {
    return options && options[name] !== undefined ? options[name] : def;
  }
  function pad2(n) { return (n < 10 ? '0' : '') + n; }

  if (typeof I.DateTimeFormat !== 'function') {
    var DTF = function DateTimeFormat(locales, options) {
      if (!(this instanceof DTF)) return new DTF(locales, options);
      this.__locale = normLocale(locales);
      this.__opts = options || {};
    };
    DTF.prototype.resolvedOptions = function () {
      return {
        locale: this.__locale, calendar: 'gregory', numberingSystem: 'latn',
        timeZone: 'UTC', hour12: false,
        year: opt(this.__opts, 'year', 'numeric'),
        month: opt(this.__opts, 'month', 'numeric'),
        day: opt(this.__opts, 'day', 'numeric')
      };
    };
    DTF.prototype.format = function (date) {
      var d = date === undefined ? new Date() : new Date(date);
      if (isNaN(d.getTime())) throw new RangeError('Invalid time value');
      var o = this.__opts, zh = isZh(this.__locale);
      var year = o.year, month = o.month, day = o.day;
      var hh = o.hour, mm = o.minute, ss = o.second, wd = o.weekday;
      if (year === undefined && month === undefined && day === undefined &&
          hh === undefined && mm === undefined && ss === undefined && wd === undefined) {
        year = 'numeric'; month = 'numeric'; day = 'numeric';
      }
      var out = '';
      if (wd !== undefined) {
        var days = zh ? ['星期日', '星期一', '星期二', '星期三', '星期四', '星期五', '星期六']
                      : ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'];
        out += days[d.getDay()] + (zh ? '' : ' ');
      }
      if (year !== undefined) out += zh ? (d.getFullYear() + '年') : (d.getFullYear() + (month !== undefined || day !== undefined ? '/' : ''));
      if (month !== undefined) {
        var m = d.getMonth() + 1;
        if (o.month === 'long') out += zh ? m + '月' : ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'][m - 1] + (day !== undefined ? ' ' : '');
        else if (o.month === '2-digit') out += (zh ? (pad2(m) + '月') : (pad2(m) + (day !== undefined ? '/' : '')));
        else out += zh ? (m + '月') : (m + (day !== undefined ? '/' : ''));
      }
      if (day !== undefined) out += zh ? (d.getDate() + '日') : (d.getDate() + (year !== undefined || month !== undefined ? '' : ''));
      if (hh !== undefined || mm !== undefined || ss !== undefined) {
        if (out && !zh) out += ', ';
        if (out && zh) out += ' ';
        var h = d.getHours();
        if (hh !== undefined) out += pad2(h) + ':';
        if (mm !== undefined) out += pad2(d.getMinutes()) + (ss !== undefined ? ':' : '');
        if (ss !== undefined) out += pad2(d.getSeconds());
      }
      return out;
    };
    DTF.prototype.formatToParts = function (date) {
      var parts = [];
      var str = this.format(date);
      parts.push({ type: 'literal', value: str });
      return parts;
    };
    I.DateTimeFormat = DTF;
  }

  if (typeof I.NumberFormat !== 'function') {
    var NF = function NumberFormat(locales, options) {
      if (!(this instanceof NF)) return new NF(locales, options);
      this.__locale = normLocale(locales);
      this.__opts = options || {};
    };
    NF.prototype.resolvedOptions = function () {
      return {
        locale: this.__locale, numberingSystem: 'latn',
        style: opt(this.__opts, 'style', 'decimal'),
        minimumIntegerDigits: opt(this.__opts, 'minimumIntegerDigits', 1),
        minimumFractionDigits: opt(this.__opts, 'minimumFractionDigits', 0),
        maximumFractionDigits: opt(this.__opts, 'maximumFractionDigits', 3),
        useGrouping: opt(this.__opts, 'useGrouping', true)
      };
    };
    function group(str) {
      var neg = str.charAt(0) === '-';
      if (neg) str = str.slice(1);
      var dot = str.indexOf('.');
      var intPart = dot < 0 ? str : str.slice(0, dot);
      var rest = dot < 0 ? '' : str.slice(dot);
      intPart = intPart.replace(/\B(?=(\d{3})+(?!\d))/g, ',');
      return (neg ? '-' : '') + intPart + rest;
    }
    NF.prototype.format = function (value) {
      var n = Number(value);
      if (isNaN(n)) return 'NaN';
      var o = this.__opts, zh = isZh(this.__locale);
      var style = opt(o, 'style', 'decimal');
      if (style === 'percent') {
        var p = n * 100;
        var ps = o.maximumFractionDigits === undefined ? String(parseFloat(p.toFixed(0))) : p.toFixed(o.maximumFractionDigits);
        return ps + (zh ? '%' : '%');
      }
      var minFd = opt(o, 'minimumFractionDigits', 0);
      var maxFd = opt(o, 'maximumFractionDigits', Math.max(minFd, 3));
      var s = n.toFixed(maxFd);
      if (maxFd > minFd && s.indexOf('.') >= 0) {
        s = s.replace(/0+$/, '');
        var dot = s.indexOf('.');
        if (dot >= 0 && s.length - dot - 1 < minFd) s = n.toFixed(minFd);
        if (s.charAt(s.length - 1) === '.') s = s.slice(0, -1);
      }
      var neg = s.charAt(0) === '-';
      if (neg) s = s.slice(1);
      if (opt(o, 'useGrouping', true)) s = group(s);
      if (neg) s = '-' + s;
      if (style === 'currency') {
        var cur = opt(o, 'currency', 'USD');
        var sym = cur === 'CNY' ? (zh ? '¥' : 'CN¥') : cur === 'USD' ? '$' : cur === 'EUR' ? '€' : cur === 'JPY' ? '¥' : cur + ' ';
        return neg ? '-' + sym + s : sym + s;
      }
      return s;
    };
    I.NumberFormat = NF;
  }

  if (typeof I.Collator !== 'function') {
    var Coll = function Collator(locales, options) {
      if (!(this instanceof Coll)) return new Coll(locales, options);
      this.__locale = normLocale(locales);
      this.__opts = options || {};
      this.compare = function (a, b) {
        var sa = String(a), sb = String(b);
        if (opt(options, 'sensitivity', 'variant') === 'base') {
          sa = sa.toLowerCase(); sb = sb.toLowerCase();
          if (sa === sb) return 0;
        }
        try { return sa.localeCompare(sb); } catch (e) { return sa < sb ? -1 : sa > sb ? 1 : 0; }
      };
    };
    Coll.prototype.resolvedOptions = function () {
      return { locale: this.__locale, usage: opt(this.__opts, 'usage', 'sort'),
               sensitivity: opt(this.__opts, 'sensitivity', 'variant') };
    };
    I.Collator = Coll;
  }

  if (typeof I.PluralRules !== 'function') {
    var PR = function PluralRules(locales, options) {
      if (!(this instanceof PR)) return new PR(locales, options);
      this.__locale = normLocale(locales);
      this.__type = opt(options, 'type', 'cardinal');
    };
    PR.prototype.select = function (n) {
      n = Math.abs(Number(n));
      return n === 1 ? 'one' : 'other';
    };
    PR.prototype.resolvedOptions = function () {
      return { locale: this.__locale, type: this.__type, pluralCategories: ['one', 'other'] };
    };
    I.PluralRules = PR;
  }
})();
