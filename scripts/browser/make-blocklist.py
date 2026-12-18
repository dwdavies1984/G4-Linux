#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""make-blocklist: G4 Linux's browser content blocker, made from EasyList and EasyPrivacy.

Reads Adblock Plus filter lists and writes WebKit content-rule lists (JSON), which
browser/compile-blocklists turns into WebKit's compiled form when the browser package
is built. Run it before a release, and commit what it writes:

  scripts/browser/make-blocklist.py [--ublock] [--cache DIR] [--offline] [--out DIR]
        [--max-rules N] [--report] [--no-patterns] [--no-cosmetic] [--generic-patterns]
        [--all-adservers]

  --ublock      also use uBlock Origin's filters (uAssets, GPLv3): its ads, privacy and
                "unbreak" lists. uBlock's own syntax (scriptlets, redirects) is skipped.
  --cache DIR   where the downloaded lists are kept (default out/blocklist-src)
  --offline     use the cached lists; download nothing
  --out DIR     where the rule lists go (default browser/blocklist)
  --max-rules N rules per list, at most (WebKit refuses more than 150000; default 60000,
                so that a G4 could compile one again in its memory if it ever had to)
  --report      print what was kept and skipped, and why
  --no-patterns, --no-cosmetic   leave out g4-patterns or g4-cosmetic
  --generic-patterns  keep the patterns that match on any host ("/ads/banner", "-ad-300x250.");
                left out by default: on top of the domain lists they blocked about 1% more
                on ordinary pages, and they double the patterns list's size compiled
  --all-adservers  keep EasyList's throwaway ad-server names too (about 27000 more rules,
                about 3 MB more on the disc; they matter mostly on streaming and download sites)

What it makes (a list is split where it grows past --max-rules). WebKit compiles each list
into one automaton, so lists are kept apart where mixing them would make it much larger:
  g4-networks.json   the big ad and tracker networks, at any depth of subdomain
                     (securepubads.g.doubleclick.net): the most valuable few hundred rules
  g4-ads.json        third-party loads from ad servers (EasyList's domains, one level of
                     subdomain: ads.example.com)
  g4-trackers.json   third-party loads from trackers (EasyPrivacy's domains)
  g4-patterns.json   third-party loads by address on shared hosts (a script on a CDN), and
                     the rules that apply on one site only
  g4-cosmetic.json   hides the commonest ad, consent and chat boxes (css-display-none)

Rules G4 Linux keeps whatever the lists say:
  * Only third-party loads are blocked (one first-party rule after each list's blocks). A
    site's own files (its sign-in, its basket, its payment page) are never touched, so the
    lists' rules for a site's own files (their "specific" and CNAME sections) are left out.
  * Sign-in, CAPTCHA, payment and fraud-check services are never blocked, on any page,
    and nothing at all is blocked on their own pages (PROTECTED below).
  * Each list ends with the lists' exceptions (@@ rules) that touch it, so they apply:
    WebKit's ignore-previous-rules only reaches rules in the same list.

The lists are dual-licensed GPLv3 / CC BY-SA 3.0 by The EasyList authors
(https://easylist.to/); uBlock Origin's filters are GPLv3 (Raymond Hill and
contributors). What this script writes carries those licences: browser/blocklist/LICENSE.
"""
import argparse, json, os, re, sys, time, urllib.request
from collections import Counter, OrderedDict

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

SOURCES = OrderedDict([
    ("easylist", "https://easylist.to/easylist/easylist.txt"),
    ("easyprivacy", "https://easylist.to/easylist/easyprivacy.txt"),
])
UBLOCK = OrderedDict([
    ("ublock-filters", "https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/filters.txt"),
    ("ublock-privacy", "https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/privacy.txt"),
    ("ublock-unbreak", "https://raw.githubusercontent.com/uBlockOrigin/uAssets/master/filters/unbreak.txt"),
])

WEBKIT_MAX_RULES = 150000

# Never blocked, and nothing blocked on their pages: signing in, proving you're a person,
# paying, and the fraud checks banks and shops run at sign-in and checkout. Blocking any
# of these can stop someone signing in or paying, which no saving is worth.
PROTECTED = sorted(set("""
accounts.google.com accounts.youtube.com apis.google.com myaccount.google.com
login.microsoftonline.com login.live.com login.microsoft.com account.live.com
appleid.apple.com idmsa.apple.com appleid.cdn-apple.com
auth0.com okta.com oktacdn.com onelogin.com duosecurity.com
google.com/recaptcha gstatic.com/recaptcha recaptcha.net hcaptcha.com
challenges.cloudflare.com arkoselabs.com funcaptcha.com friendlycaptcha.com
paypal.com paypalobjects.com braintreegateway.com braintree-api.com
stripe.com stripe.network checkout.com adyen.com adyenpayments.com
klarna.com klarnaservices.com afterpay.com clearpay.co.uk laybuy.com
pay.google.com payments.google.com squareup.com squarecdn.com
authorize.net cybersource.com worldpay.com cardinalcommerce.com
visa.com mastercard.com americanexpress.com
polipayments.com windcave.com paymentexpress.com
online-metrix.net forter.com riskified.com sift.com siftscience.com kaxsdc.com signifyd.com
px-cdn.net px-cloud.net perimeterx.net captcha-delivery.com datadome.co
""".split()))

# The commonest boxes for adverts, cookie and consent banners, and chat bubbles, by class
# or id (cheap for WebKit to match: it looks these up by name). Hidden on every page.
COSMETIC_COMMON = """
.adsbygoogle ins.adsbygoogle .ad-slot .ad-container .ad-wrapper .ad-banner .ad-unit .adunit
.advert .advertisement .advertising .ad-leaderboard .ad-mpu .ad-placeholder .ad-block .adBox
.adContainer .adWrapper .adSlot .AdSlot .dfp-ad .dfp-slot .gpt-ad .google-ad .sponsored-ad
#ad-container #ad-wrapper #ad-banner #ad-leaderboard #ad-header #ad-footer #ad-sidebar #ads
#advert #advertisement #leaderboard-ad #top-ad #topAd #sidebar-ad #google_ads_frame1
amp-ad amp-embed amp-sticky-ad .trc_rbox_container #taboola-below-article-thumbnails
.taboola .OUTBRAIN .ob-widget .ob-smartfeed-wrapper .mgid-container .revcontent
.teads-inread .sticky-ad .ad-sticky .adhesion-ad .anchor-ad .bottom-ad
#onetrust-consent-sdk #onetrust-banner-sdk #CybotCookiebotDialog #CybotCookiebotDialogBodyUnderlay
.qc-cmp2-container #qc-cmp2-container #didomi-host #didomi-notice #truste-consent-track
#usercentrics-root #cmpbox #cmpwrapper .fc-consent-root #cookie-law-info-bar
#cmplz-cookiebanner-container .cmplz-cookiebanner #moove_gdpr_cookie_info_bar .cc-window
.cookie-banner #cookie-banner #cookie-notice #cookieConsent .cookie-consent #gdpr-banner
#intercom-container .intercom-lightweight-app #drift-widget-container #drift-frame-controller
#hubspot-messages-iframe-container #zsiq_float .zsiq_floatmain #tidio-chat .crisp-client
#chat-widget-container #fc_frame #tawkchat-container #olark-wrapper #launcher-frame
""".split()
# A few attribute selectors, too common to leave out, though WebKit checks them on every element.
COSMETIC_ATTRIBUTE = [
    '[id^="div-gpt-ad"]', '[id^="google_ads_iframe"]', '[id^="taboola-"]',
    '[id^="sp_message_container_"]', '[data-ad-slot]', 'iframe[src*="doubleclick.net"]',
]
COSMETIC_TOKENS = re.compile(r"(^|[-_])(ad|ads|advert|adverts|advertisement|advertising|sponsor|sponsored|banner-ad|adslot|adunit|dfp|gpt)([-_]|$)", re.I)
COSMETIC_MAX = 600

ALL_TYPES = ["image", "style-sheet", "script", "font", "media", "fetch", "websocket",
             "ping", "other", "child-document", "svg-document"]
TYPE_MAP = {
    "script": ["script"], "image": ["image"], "stylesheet": ["style-sheet"], "css": ["style-sheet"],
    "font": ["font"], "media": ["media"], "xmlhttprequest": ["fetch"], "xhr": ["fetch"],
    "subdocument": ["child-document"], "frame": ["child-document"], "websocket": ["websocket"],
    "ping": ["ping"], "beacon": ["ping"], "other": ["other"], "object": [], "object-subrequest": [],
}
# Options whose rules can't be expressed as WebKit content rules (or aren't wanted): skipped.
SKIP_OPTIONS = {"redirect", "redirect-rule", "removeparam", "queryprune", "csp", "rewrite",
                "replace", "header", "permissions", "urltransform", "uritransform", "cname",
                "to", "denyallow", "method", "webrtc", "inline-script", "inline-font", "empty",
                "mp4", "genericblock", "sitekey", "rewrite", "urlskip", "reason", "ipaddress",
                "removeheader", "jsonprune", "header", "strict1p", "1p", "first-party",
                "~third-party", "~3p", "badfilter", "match-case-insensitive"}

SEP = "[^a-zA-Z0-9_.%-]"          # Adblock's ^ in the middle of an address
# "||example.com^" is example.com or any subdomain. Matching any depth of subdomain makes
# WebKit's automaton (and so the compiled list) about twice the size, as it has to keep
# track of every place the name might start; one level (ads.example.com) covers nearly
# every ad and tracker address, and the big networks, whose addresses go deeper
# (securepubads.g.doubleclick.net), get any depth.
HOST_PREFIX = "^[^:]+://+([^/:]*\\.)?"          # any depth
ONE_LABEL = "^[^:]+://+([a-z0-9_-]+\\.)?"       # none or one
DEEP = set("""
doubleclick.net googlesyndication.com googleadservices.com google-analytics.com
googletagmanager.com googletagservices.com adnxs.com amazon-adsystem.com criteo.com criteo.net
rubiconproject.com pubmatic.com openx.net casalemedia.com indexww.com 3lift.com adsrvr.org
demdex.net omtrdc.net everesttech.net scorecardresearch.com quantserve.com quantcount.com
moatads.com adsafeprotected.com doubleverify.com taboola.com outbrain.com teads.tv
smartadserver.com yieldmo.com gumgum.com sharethrough.com media.net contextweb.com lijit.com
sovrn.com bidswitch.net adform.net smaato.net chartbeat.com chartbeat.net hotjar.com
nr-data.net segment.io mixpanel.com imrworldwide.com krxd.net bluekai.com rlcdn.com
crwdcntrl.net agkn.com tapad.com mathtag.com adsymptotic.com 2mdn.net serving-sys.com
flashtalking.com innovid.com spotxchange.com springserve.com tremorhub.com rfihub.com
zemanta.com revcontent.com mgid.com connatix.com primis.tech adthrive.com mediavine.com
ezoic.net yieldlove.com adition.com adscale.de pubmine.com bing.com clarity.ms
slickstream.com rkdms.com btloader.com id5-sync.com liadm.com
""".split())
# Sections of a list about a site's own files ("first-party"): their rules only matter on
# that site, where G4 Linux blocks nothing of the site's own, so they're left out unless
# they say third-party or name the sites they're for. The CNAME sections are trackers
# served under a site's own name: first-party, so the same.
FIRST_PARTY_SECTIONS = re.compile(r"_specific(_block)?(_popup)?\.txt|_specific_(international|abp|uBO|perimeterx)\.txt")
DROP_SECTIONS = re.compile(r"_specific_cname_")
# EasyList's ad-server section is mostly throwaway names for pop-under and malvertising
# networks (0019x.com, 9f45b51c.com, words on .site or .cfd), changed weekly and met on
# few sites but costly to compile (they share no beginnings): left out unless
# --all-adservers. Ordinary pages use the established networks, which stay.
ADSERVER_SECTIONS = re.compile(r"_adservers(_popup)?\.txt")
THROWAWAY_TLDS = set("""site online space website cfd cyou qpon rest click top xyz icu buzz sbs bond
lol quest autos boats homes motorcycles monster beauty hair makeup skin yachts mom""".split())


def throwaway(host):
    reg = registrable(host)
    name, tld = reg.split(".")[0], reg.rsplit(".", 1)[-1]
    return tld in THROWAWAY_TLDS or sum(c.isdigit() for c in name) >= 4 or \
        bool(re.fullmatch(r"[0-9a-f]{8,}", name) and re.search(r"[0-9]", name))
PLAIN = re.compile(r"[a-z0-9.\-]+")


def log(*a):
    print(*a, file=sys.stderr)


def fetch(name, url, cache, offline):
    path = os.path.join(cache, name + ".txt")
    if not offline and (not os.path.exists(path) or time.time() - os.path.getmtime(path) > 6 * 3600):
        log(f"downloading {url}")
        req = urllib.request.Request(url, headers={"User-Agent": "g4linux-make-blocklist/1"})
        data = urllib.request.urlopen(req, timeout=120).read()
        with open(path + ".part", "wb") as f:
            f.write(data)
        os.replace(path + ".part", path)
    if not os.path.exists(path):
        sys.exit(f"make-blocklist: {path} is missing (run without --offline)")
    text = open(path, encoding="utf-8", errors="replace").read()
    head = {}
    for line in text.splitlines()[:40]:
        m = re.match(r"!\s*(Version|Last modified|Title|Commit):\s*(.*)", line)
        if m:
            head[m.group(1).lower()] = m.group(2).strip()
    return text, head


def escape_literal(s):
    out = []
    for ch in s:
        if ch == "*":
            out.append(".*")
        elif ch == "^":
            out.append(SEP)
        elif ch in ".?+()[]{}\\$|":
            out.append("\\" + ch)
        else:
            out.append(ch)
    return "".join(out)


def registrable(host):
    parts = host.split(".")
    n = 3 if len(parts) > 2 and parts[-2] in ("co", "com", "net", "org", "gov", "ac") and len(parts[-1]) == 2 else 2
    return ".".join(parts[-n:])


def pattern_to_filters(pat, deep=False):
    """An Adblock address pattern -> WebKit url-filters (one or two), or None."""
    if not pat or any(ord(c) > 127 for c in pat):
        return None
    if pat.startswith("/") and pat.endswith("/") and len(pat) > 2:
        return None                              # regular-expression rules: skipped
    start = ""
    if pat.startswith("||"):
        pat = pat[2:]
        m = re.match(r"[a-z0-9.\-]+", pat.lower())
        if not m or not m.group(0):
            return None
        host, rest = pat[:m.end()].lower(), pat[m.end():]
        start = HOST_PREFIX if deep or registrable(host.strip(".")) in DEEP else ONE_LABEL
        if rest.startswith("^"):
            body = escape_literal(host) + "[/:]" + escape_literal(rest[1:])
        else:
            body = escape_literal(host) + escape_literal(rest)
    elif pat.startswith("|"):
        start = "^"
        body = escape_literal(pat[1:])
    else:
        body = escape_literal(pat.lstrip("*"))
    end = ""
    if body.endswith("\\|"):
        body, end = body[:-2], "$"
    while body.endswith(".*"):
        body = body[:-2]
    body = re.sub(r"(\.\*)+", ".*", body)
    # A trailing ^ also matches the end of the address: two rules, as there's no "or".
    filters = [start + body + end]
    if body.endswith(SEP) and not end and not body.endswith("[/:]"):
        filters.append(start + body[:-len(SEP)] + "$")
    for f in filters:
        if not webkit_filter_ok(f):
            return None
    # Too short to be safe without an anchor: "ad", "/ad"...
    literal = re.sub(r"\\.|\[[^\]]*\]|\.\*|[\^$]", "", body)
    if not start and len(literal) < 5:
        return None
    return filters


def webkit_filter_ok(f):
    """What WebKit's URLFilterParser accepts: ASCII; ., [classes], ?, *, +, groups without |;
    ^ only first, $ only last; no {n}, \\d, \\w, \\s, \\b or back-references."""
    if "|" in f.replace("\\|", "") or "{" in f.replace("\\{", ""):
        return False
    if re.search(r"(?<!\\)\\[dDwWsSbB0-9]", f):
        return False
    if re.search(r"(?<!\\)\^", f[1:].replace("[^", "[")):
        return False
    core = f[:-1] if f.endswith("$") and not f.endswith("\\$") else f
    if re.search(r"(?<!\\)\$", core):
        return False
    return f not in (".*", "^.*", "")


def parse_domains(value):
    """domain=a.com|~b.com -> (if-domain, unless-domain) WebKit lists, or None."""
    yes, no = [], []
    for d in value.split("|"):
        d = d.strip().lower()
        neg = d.startswith("~")
        d = d.lstrip("~")
        if not d or not PLAIN.fullmatch(d) or d.endswith(".*") or "*" in d:
            continue
        (no if neg else yes).append("*" + d)
    if yes and no:
        return None                 # WebKit takes one or the other: leave the rule out
    return yes, no


class Rule:
    __slots__ = ("exception", "filters", "types", "if_domain", "unless_domain", "third",
                 "important", "case", "host", "has_path", "source", "page_level", "popup")


def parse_network(line, source):
    r = Rule()
    r.exception = line.startswith("@@")
    body = line[2:] if r.exception else line
    opts = []
    if "$" in body:
        i = body.rfind("$")
        # A $ inside a regular expression isn't an option separator.
        if not (body.startswith("/") and body[i - 1:i] == "/" and False):
            body, opts = body[:i], [o.strip() for o in body[i + 1:].split(",") if o.strip()]
    types, neg_types = set(), set()
    r.if_domain, r.unless_domain = [], []
    r.important = r.case = r.popup = False
    r.page_level = None
    third = None
    for o in opts:
        key, _, val = o.partition("=")
        key = key.lower()
        if key in ("domain", "from"):
            parsed = parse_domains(val)
            if parsed is None:
                return None, "mixed domain= lists"
            r.if_domain, r.unless_domain = parsed
            if not r.if_domain and not r.unless_domain:
                return None, "domain= with wildcards only"
        elif key in ("third-party", "3p", "strict3p"):
            third = True
        elif key in ("important",):
            r.important = True
        elif key == "match-case":
            r.case = True
        elif key in ("document", "doc"):
            if not r.exception:
                return None, "blocks whole pages ($document)"
            r.page_level = "all"
        elif key in ("elemhide", "ehide", "generichide", "ghide", "specifichide", "shide"):
            if not r.exception:
                return None, "cosmetic option on a block"
            r.page_level = "cosmetic"
        elif key in ("all",):
            pass
        elif key == "popup":
            r.popup = True
        elif key.lstrip("~") in TYPE_MAP:
            (neg_types if key.startswith("~") else types).update(TYPE_MAP[key.lstrip("~")] or ["(none)"])
        elif key in SKIP_OPTIONS or key.lstrip("~") in SKIP_OPTIONS:
            return None, f"${key}"
        else:
            return None, f"unknown ${key}"
    r.third = bool(third)
    types.discard("(none)")
    if r.popup and not types:
        r.types = ["popup"]
    elif types:
        r.types = sorted(types)
    elif neg_types:
        r.types = [t for t in ALL_TYPES if t not in neg_types]
    else:
        r.types = None
    if r.types == [] and not r.page_level:
        return None, "only $object (no plug-ins here)"
    filters = pattern_to_filters(body) if body not in ("", "*") else [".*"]
    if filters is None:
        return None, "pattern WebKit can't express"
    if filters == [".*"] and not (r.if_domain or r.unless_domain):
        return None, "matches everything"
    r.filters = filters
    m = re.match(r"\|\|([a-z0-9.\-]+)(\^|$)?(.*)", body.lower())
    r.host = m.group(1) if m else None
    r.has_path = bool(m and (m.group(3) or "").strip("^*|")) if m else True
    r.source = source
    return r, None


def protected(host):
    if not host:
        return False
    for p in PROTECTED:
        d = p.split("/")[0]
        if host == d or host.endswith("." + d):
            return True
    return False


def webkit_rule(r, url_filter, action):
    trig = OrderedDict([("url-filter", url_filter)])
    if r.case:
        trig["url-filter-is-case-sensitive"] = True
    if r.types:
        trig["resource-type"] = r.types
    if action == "block" and r.important:
        trig["load-type"] = ["third-party"]   # after the first-party rule: needs its own
    if r.if_domain:
        trig["if-domain"] = r.if_domain
    elif r.unless_domain:
        trig["unless-domain"] = r.unless_domain
    return OrderedDict([("trigger", trig), ("action", {"type": action})])


def cosmetic_selector_ok(sel):
    if any(ord(c) > 127 for c in sel) or len(sel) > 120:
        return False
    if re.search(r":(has|has-text|xpath|matches-css|upward|remove|style|min-text-length|watch-attr|others|-abp)", sel):
        return False
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--ublock", action="store_true")
    ap.add_argument("--cache", default=os.path.join(ROOT, "out", "blocklist-src"))
    ap.add_argument("--offline", action="store_true")
    ap.add_argument("--out", default=os.path.join(ROOT, "browser", "blocklist"))
    ap.add_argument("--max-rules", type=int, default=60000)
    ap.add_argument("--report", action="store_true")
    ap.add_argument("--no-cosmetic", action="store_true")
    ap.add_argument("--no-patterns", action="store_true")
    ap.add_argument("--all-adservers", action="store_true")
    ap.add_argument("--generic-patterns", action="store_true")
    a = ap.parse_args()
    if not 1000 <= a.max_rules <= WEBKIT_MAX_RULES:
        sys.exit(f"--max-rules must be 1000..{WEBKIT_MAX_RULES}")
    os.makedirs(a.cache, exist_ok=True)
    sources = OrderedDict(SOURCES)
    if a.ublock:
        sources.update(UBLOCK)

    skipped = Counter()
    rules, badfilters, cosmetic_generic, cosmetic_exc = [], set(), [], set()
    versions = OrderedDict()
    for name, url in sources.items():
        text, head = fetch(name, url, a.cache, a.offline)
        versions[name] = head.get("version") or head.get("last modified") or head.get("commit") or "?"
        depth, section = 0, ""
        for line in text.splitlines():
            line = line.strip()
            m = re.match(r"! \*\*\* (\S+) \*\*\*", line)
            if m:
                section = m.group(1)
                continue
            if section and DROP_SECTIONS.search(section):
                skipped["first-party (CNAME) section"] += 1
                continue
            if line.startswith("!#if"):
                depth += 1
                continue
            if line.startswith("!#endif"):
                depth = max(0, depth - 1)
                continue
            if depth or not line or line.startswith("!") or line.startswith("["):
                continue
            if "#@#" in line:
                dom, _, sel = line.partition("#@#")
                if not dom:
                    cosmetic_exc.add(sel)
                continue
            if re.search(r"#[?$%@]?#|#\+js|##\^|#\$\?#", line):
                if line.startswith("##") and "#" not in line[2:3] and not line.startswith("##+") \
                        and not line.startswith("##^"):
                    cosmetic_generic.append((line[2:], name))
                else:
                    skipped["site-specific cosmetic or script rule"] += 1
                continue
            if line.endswith("$badfilter") or ",badfilter" in line or "$badfilter," in line:
                badfilters.add(re.sub(r"(\$|,)badfilter(?=,|$)", "", line).rstrip("$,"))
                continue
            r, why = parse_network(line, name)
            if r is None:
                skipped[why] += 1
                continue
            if not a.all_adservers and not r.exception and r.host and not r.has_path and \
                    section and ADSERVER_SECTIONS.search(section) and throwaway(r.host):
                skipped["throwaway ad-server name (--all-adservers keeps them)"] += 1
                continue
            if not r.exception and section and FIRST_PARTY_SECTIONS.search(section) \
                    and not r.third and not r.if_domain and not r.unless_domain:
                skipped["a site's own files (first-party section)"] += 1
                continue
            r_text = line
            rules.append((r_text, r))

    # Kept rules, by kind and in order of value.
    seen = set()
    ads, trackers, networks, patterns, exceptions, important, page_allow, cosmetic_allow = [], [], [], [], [], [], [], []
    for text, r in rules:
        if text in badfilters:
            skipped["cancelled by $badfilter"] += 1
            continue
        if not r.exception and protected(r.host):
            skipped["protected sign-in or payment service"] += 1
            continue
        if r.exception:
            if r.page_level == "all":
                for d in (r.if_domain or ([("*" + r.host)] if r.host and not r.has_path else [])):
                    page_allow.append(d)
                continue
            if r.page_level == "cosmetic":
                for d in (r.if_domain or ([("*" + r.host)] if r.host and not r.has_path else [])):
                    cosmetic_allow.append(d)
                continue
            for f in r.filters:
                exceptions.append(webkit_rule(r, f, "ignore-previous-rules"))
            continue
        out = []
        for f in r.filters:
            key = (f, tuple(r.types or ()), tuple(r.if_domain), tuple(r.unless_domain), r.case)
            if key in seen:
                skipped["duplicate"] += 1
                continue
            seen.add(key)
            out.append(webkit_rule(r, f, "block"))
        if not out:
            continue
        plain_domain = r.host and not r.has_path and not r.types and not r.if_domain \
            and not r.unless_domain and not r.case
        if r.important:
            important += out
        elif out[0]["trigger"]["url-filter"].startswith(HOST_PREFIX):
            networks += out           # any depth: a list of its own (see DEEP)
        elif plain_domain and r.source in ("easylist", "ublock-filters"):
            ads += out
        elif plain_domain:
            trackers += out
        elif r.host or r.if_domain or r.unless_domain or a.generic_patterns:
            patterns += out
        else:
            skipped["address pattern on any host (--generic-patterns keeps them)"] += 1

    # A tracker domain the ad list blocks already needn't be in both.
    ad_filters = {x["trigger"]["url-filter"] for x in ads}
    before = len(trackers)
    trackers = [x for x in trackers if x["trigger"]["url-filter"] not in ad_filters]
    skipped["duplicate"] += before - len(trackers)
    # A path on a host the domain lists block whole is blocked already: only patterns for
    # hosts they leave alone (shared hosts and CDNs: a script on cdn.jsdelivr.net, a pixel
    # on www.facebook.com) are worth their place.
    whole = set()
    for x in networks + ads + trackers:
        m = re.match(r"\^\[\^:\]\+://\+\((?:\[\^/:\]\*|\[a-z0-9_-\]\+)\\\.\)\?([a-z0-9\\.\-]+)\[/:\]$", x["trigger"]["url-filter"])
        if m and len(x["trigger"]) == 1:
            whole.add(m.group(1).replace("\\", ""))
    def covered(x):
        m = re.match(r"\^\[\^:\]\+://\+\((?:\[\^/:\]\*|\[a-z0-9_-\]\+)\\\.\)\?([a-z0-9\\.\-]+)", x["trigger"]["url-filter"])
        if not m or "if-domain" in x["trigger"] or "unless-domain" in x["trigger"]:
            return False
        parts = m.group(1).replace("\\", "").split(".")
        return any(".".join(parts[i:]) in whole for i in range(len(parts) - 1))
    before = len(patterns)
    patterns = [x for x in patterns if not covered(x)]
    skipped["path on a host blocked whole already"] += before - len(patterns)
    if a.no_patterns:
        patterns = []

    # The safety net at the end of every network list: protected services, wherever they
    # load, and anything at all on their own pages; then sites the lists say to leave alone.
    tail = []
    for p in PROTECTED:
        host, _, path = p.partition("/")
        f = ONE_LABEL + re.escape(host).replace("\\-", "-") + "[/:]" + (re.escape(path) if path else "")
        tail.append(OrderedDict([("trigger", {"url-filter": f}), ("action", {"type": "ignore-previous-rules"})]))
    tail.append(OrderedDict([("trigger", OrderedDict([("url-filter", ".*"), ("if-domain",
                ["*" + p for p in PROTECTED if "/" not in p])])), ("action", {"type": "ignore-previous-rules"})]))
    page_allow = sorted(set(page_allow))
    for i in range(0, len(page_allow), 200):
        tail.append(OrderedDict([("trigger", OrderedDict([("url-filter", ".*"), ("if-domain", page_allow[i:i + 200])])),
                                 ("action", {"type": "ignore-previous-rules"})]))

    # Cosmetic: the common boxes, then the lists' own generic class and id selectors that
    # look like adverts, up to COSMETIC_MAX.
    selectors = list(OrderedDict.fromkeys(COSMETIC_COMMON))
    for sel, src in cosmetic_generic:
        if len(selectors) >= COSMETIC_MAX:
            break
        if sel in cosmetic_exc or not cosmetic_selector_ok(sel):
            continue
        m = re.fullmatch(r"(?:[a-z]+)?([#.])([A-Za-z][\w-]*)", sel)
        if m and COSMETIC_TOKENS.search(m.group(2)) and sel not in selectors:
            selectors.append(sel)
    cosmetic = []
    if not a.no_cosmetic:
        for sel in COSMETIC_ATTRIBUTE + selectors:
            cosmetic.append(OrderedDict([("trigger", {"url-filter": ".*"}),
                                         ("action", OrderedDict([("type", "css-display-none"), ("selector", sel)]))]))
        allow = sorted(set(cosmetic_allow) | set(page_allow) | {"*" + p for p in PROTECTED if "/" not in p})
        for i in range(0, len(allow), 200):
            cosmetic.append(OrderedDict([("trigger", OrderedDict([("url-filter", ".*"), ("if-domain", allow[i:i + 200])])),
                                         ("action", {"type": "ignore-previous-rules"})]))

    # Exceptions only go into lists they could affect.
    def exceptions_for(block_rules):
        hosts = set()
        generic = False
        for x in block_rules:
            m = re.match(r"\^\[\^:\]\+://\+\((?:\[\^/:\]\*|\[a-z0-9_-\]\+)\\\.\)\?([a-z0-9\\.\-]+)", x["trigger"]["url-filter"])
            if m:
                hosts.add(m.group(1).replace("\\", ""))
            else:
                generic = True
        out = []
        for e in exceptions:
            f = e["trigger"]["url-filter"]
            m = re.match(r"\^\[\^:\]\+://\+\((?:\[\^/:\]\*|\[a-z0-9_-\]\+)\\\.\)\?([a-z0-9\\.\-]+)", f)
            if not m:
                if generic:
                    out.append(e)
                continue
            h = m.group(1).replace("\\", "")
            parts = h.split(".")
            if generic or any(".".join(parts[i:]) in hosts for i in range(len(parts) - 1)):
                out.append(e)
        return out

    lists = OrderedDict()
    # The blocks above it apply to third-party loads only: one rule, rather than
    # "load-type" on each (a fifth of a list's size, compiled).
    FIRST_PARTY = OrderedDict([("trigger", OrderedDict([("url-filter", ".*"), ("load-type", ["first-party"])])),
                               ("action", {"type": "ignore-previous-rules"})])

    def put(name, block_rules, extra_tail=()):
        if not block_rules:
            return
        exc = exceptions_for(block_rules)
        room = a.max_rules - len(exc) - len(tail) - len(extra_tail) - 1
        if room < 1000:
            sys.exit(f"make-blocklist: {name}: {len(exc)} exceptions leave no room under --max-rules")
        chunks = [block_rules[i:i + room] for i in range(0, len(block_rules), room)]
        for n, chunk in enumerate(chunks, 1):
            key = name if len(chunks) == 1 else f"{name}-{n}"
            lists[key] = chunk + [FIRST_PARTY] + exc + list(extra_tail) + tail

    put("g4-networks", networks)
    put("g4-ads", ads)
    put("g4-trackers", trackers)
    put("g4-patterns", patterns, important)
    if cosmetic:
        lists["g4-cosmetic"] = cosmetic

    os.makedirs(a.out, exist_ok=True)
    for f in os.listdir(a.out):
        if f.startswith("g4-") and f.endswith(".json"):
            os.remove(os.path.join(a.out, f))
    index = []
    for name, rs in lists.items():
        assert len(rs) <= WEBKIT_MAX_RULES
        path = os.path.join(a.out, name + ".json")
        with open(path, "w") as f:
            # One rule a line: small diffs in git when the lists change.
            f.write("[\n" + ",\n".join(json.dumps(x, separators=(",", ":")) for x in rs) + "\n]\n")
        index.append(f"{name}\t{len(rs)}")
        log(f"{name}: {len(rs)} rules, {os.path.getsize(path) // 1024} KiB")
    with open(os.path.join(a.out, "SOURCES"), "w") as f:
        f.write("# Made by scripts/browser/make-blocklist.py" + (" --ublock" if a.ublock else "") +
                f" on {time.strftime('%Y-%m-%d', time.gmtime())}\n")
        for name, url in sources.items():
            f.write(f"{name}\t{versions[name]}\t{url}\n")
        f.write("# list\trules\n" + "\n".join(index) + "\n")
    log(f"kept: {len(networks)} big-network rules, {len(ads)} ad domains, {len(trackers)} tracker domains, {len(patterns)} patterns, "
        f"{len(important)} important, {len(exceptions)} exceptions, {len(page_allow)} sites left alone, "
        f"{len(cosmetic)} cosmetic")
    if a.report:
        for why, n in skipped.most_common():
            log(f"  skipped {n:6d}  {why}")


if __name__ == "__main__":
    main()
