#include "service/adblock.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace nativetv {
namespace service {
namespace {
const char *const kMarker =
    "# LG Ad & Telemetry Blackhole (lg-webos-dashboard)";
const char *const kLegacyMarker =
    "# LG Ad & Telemetry Blackhole (lg-webos-mqtt)";
// Heads the lines carried over from other tools: a sinkhole above it in the table's
// own file is the table's, and one under it another tool's.
const char *const kKeptHeader = "# Kept from /etc/hosts, where other tools put them";

const std::vector<std::string> kAdHosts = {
    "ad.lgappstv.com", "ad.lgsmartad.com", "info.lgsmartad.net",
    "lgad.cjpowercast.com", "ibis.lgappstv.com", "ibs.lgappstv.com",
    "lgsmartad.com", "rdx.lgtvcommon.com", "aic.lgtvcommon.com",
    "smartad.lge.com", "smartclip.com", "smartclip-services.com",
    "yumenetworks.com", "alphonso.tv", "lgads.tv", "ad-inserter.alphonso.tv",
    "config-overlay-ads.alphonso.tv", "prov-lg.alphonso.tv",
    "prov.alphonso.tv", "eulacheck.alphonso.tv", "bl-server.alphonso.tv",
    "clockskew.alphonso.tv", "acrdb.alphonso.tv", "ads.alphonso.tv",
    "api.alphonso.tv", "tvads.alphonso.tv", "sync.alphonso.tv",
    "tr.alphonso.tv", "tn.alphonso.tv", "insights.alphonso.tv",
    "bwlkup.alphonso.tv", "eu-acr86.alphonso.tv",
    "ad.doubleclick.net", "googleads.g.doubleclick.net",
    "stats.g.doubleclick.net", "securepubads.g.doubleclick.net",
    "pubads.g.doubleclick.net", "cm.g.doubleclick.net",
    "adclick.g.doubleclick.net", "fls.doubleclick.net",
    "static.doubleclick.net", "adservice.google.com",
    "www.googleadservices.com", "pagead2.googlesyndication.com",
    "pagead.googlesyndication.com", "tpc.googlesyndication.com",
    "www.google-analytics.com", "ssl.google-analytics.com",
    "region1.google-analytics.com", "analytics.google.com",
    "app-measurement.com", "aax.amazon-adsystem.com",
    "aax-us-east.amazon-adsystem.com", "aax-eu.amazon-adsystem.com",
    "c.amazon-adsystem.com", "mads.amazon-adsystem.com",
    "s.amazon-adsystem.com", "device-metrics-us.amazon.com",
    "device-metrics-us-2.amazon.com", "bat.bing.com", "ads.msn.com",
    "adnxs.com", "ib.adnxs.com", "secure.adnxs.com", "acdn.adnxs.com",
    "prebid.adnxs.com", "ads.pubmatic.com", "image6.pubmatic.com",
    "image8.pubmatic.com", "hbopenbid.pubmatic.com",
    "fastlane.rubiconproject.com", "pixel.rubiconproject.com",
    "token.rubiconproject.com", "eus.rubiconproject.com", "us-u.openx.net",
    "us-ads.openx.net", "rtb.openx.net", "sync.adap.tv",
    "ads.adaptv.advertising.com", "adsrvr.org", "ad.adsrvr.org",
    "insight.adsrvr.org", "match.adsrvr.org", "d.turn.com", "r.turn.com",
    "ads.stickyadstv.com", "sb.scorecardresearch.com",
    "b.scorecardresearch.com", "pixel.quantserve.com",
    "secure.quantserve.com", "edge.quantserve.com", "rules.quantcount.com",
    "pixel.adsafeprotected.com", "static.adsafeprotected.com",
    "js.adsrvr.org", "px.moatads.com", "z.moatads.com",
    "js-agent.newrelic.com", "bam.nr-data.net", "api.segment.io",
    "cdn.segment.com", "cdn.segment.io", "api2.amplitude.com",
    "api.amplitude.com", "api-js.mixpanel.com", "api.mixpanel.com",
    "cdn.mxpnl.com", "events.appsflyer.com", "t.appsflyer.com",
    "app.adjust.com", "sessions.bugsnag.com",
    // From Life's Good Without Spying's SmartAd, ACR and APM lists (native-tv/
    // third_party/adblock-domains/SOURCE.md); their classification is that
    // project's, not a capture of ours.
    "ruc.cdpbeacon.lgtvcommon.com", "eic-rum.elsa.lgecloudapm.com",
    "lgecloudapm.com", "tracking.lgtvsdp.com",
    // /usr/sbin/remotediag on an OLED77C5PUA (webOS 11.2.0), measured by
    // upstream Glasshouse, not by us: where it sends screen captures and logs
    // once LG support starts a session. Nothing else names them.
    "rone-aic.lge.com", "rone-eic.lge.com", "rone-kic.lge.com",
    "rone-saic.lge.com", "rone-tv-aic.lge.com", "rone-tv-cic.lge.com",
    "rone-tv-eic.lge.com", "rone-tv-kic.lge.com", "rone-tv-saic.lge.com"
};

// The firmware puts a region or the TV's country in front of these (gb.info.
// lgsmartad.com, aic.cdpbeacon.lgtvcommon.com) and a hosts file matches whole
// names only, so each is listed with LG's regions and the TV's country; every
// country would make the table too slow to read on a B8 (upstream measured a
// lookup in a 74 KB table at about 4 ms there).
const std::vector<std::string> kRegionalNames = {
    "ad.lgsmartad.com", "info.lgsmartad.com", "ads.lgtvcommon.com",
    "videoads.lgtvcommon.com", "rdx2.lgtvsdp.com",
    // sdx's report upload URL on a C4 (webOS 10.3.1): us.rdx2.nextlgsdp.com.
    // Under the clock servers' domain, so it waits for the clock with them.
    "rdx2.nextlgsdp.com",
    // The Content Store posts its request logs, with the wired MAC address, to
    // <first label of its API host>.elastic.lgwebostv.com.
    "elastic.lgwebostv.com", "ibs.lgappstv.com", "ibsstat.lgappstv.com",
    "cdpbeacon.lgtvcommon.com", "cdpbeacon2.lgtvcommon.com",
    "wau.lgtvcommon.com",
    // adlogservice, a script LG updates over the air, posts app and channel
    // use with the TV's MAC address to aic.api.adts.lgtvcommon.com, gated on
    // the general terms alone (OLED77C5PUA, webOS 11.2.0).
    "api.adts.lgtvcommon.com"
};
const std::vector<std::string> kRegionPrefixes = {"aic", "eic", "kic", "eu"};
// The macro-regions LG's SDP names use, which its ad servers take too: a C1 (webOS
// 6.5) looked up eu7.info.lgsmartad.com (upstream Glasshouse #1687). On those
// servers only: every regional name with them would take the Everything tier's
// table past what a B8 reads quickly.
const std::vector<std::string> kAdMacroRegions = {"eu7", "af", "as", "la", "me", "na"};
const std::vector<std::string> kAdMacroRegionNames = {"ad.lgsmartad.com", "info.lgsmartad.com"};
const std::vector<std::string> kFallbackCountries = {
    "us", "gb", "au", "br", "ca", "de", "fr"
};
const std::vector<std::string> kPlatformHosts = {
    "lgtvsdp.com", "us.lgtvsdp.com", "gb.lgtvsdp.com", "eu.lgtvsdp.com",
    "ngfts.lge.com", "aic-ngfts.lge.com", "eic-ngfts.lge.com",
    "lgchhomeapp.lgtvcommon.com",
    // Home, account and pairing hosts that also carry tracking, so they stay
    // in this tier whatever list groups them with tracking.
    "config.lgtvsdp.com", "thetake.com", "pnv.lgtvcommon.com",
    "wiseresource.lgtvcommon.com", "qcardservice.lgtvcommon.com",
    "ruc.homeprv.lgtvcommon.com", "ruc.nudge.lgtvcommon.com",
    "ruc.recommend.lgtvcommon.com", "ruc.service.lgtvcommon.com",
    "ruc.wiseconfig.lgtvcommon.com", "ruc.api.lgtviot.com",
    "ruc.commonpush.lgtviot.com", "ruc.push.lgtviot.com",
    "ruc.sports.lgtviot.com", "qt2-kic.lgtviot.com", "ruc-op-lss.lgthinq.com",
    "it-service.lgthinq.com", "lgthinq.com", "lss.lgthinq.com",
    "noti.lgthinq.com", "prd-api.lgthinq.com",
    // LG Channels depends on Pluto and Xumo as well as LG's own hosts.
    "eic.lgchhomeapp.lgtvcommon.com", "app-lgwebos.pluto.tv", "sp.pluto.tv",
    "tags.tiqcdn.com", "lg-channelplus-eu-beacons.xumo.com",
    "lg-channelplus-eu-mds.xumo.com", "bss.lgechannel.com", "lgechannel.com",
    "ueiwsp.com", "www.ueiwsp.com",
    // Amazon's Alexa SDK (libAVSCommon) fetches /generate_204 from it on a
    // timer to tell whether the TV is online, while Alexa runs; blocked,
    // Alexa reads the TV as offline.
    "avsxappcaptiveportal.com",
    // Google's push messaging endpoints (Firebase Cloud Messaging): a service
    // the apps use, not an ad or telemetry host, so apps lose push here.
    "mtalk.google.com", "device-provisioning.googleapis.com"
};
// The ThinQ cloud and LG's account service, so the LG ThinQ app loses the TV
// on this tier; listed bare and with LG's regions and the TV's country.
const std::vector<std::string> kPlatformRegional = {
    "lgtviot.com", "api.lgtviot.com", "ocp.lgtviot.com",
    "commonpush.lgtviot.com", "push.lgtviot.com", "sports.lgtviot.com",
    "buddy.lgtviot.com", "lgeapi.com",
    // LG Channels' content API: blocked, its /dashboard and /gnb calls fail and
    // the app shows NH501 (upstream Glasshouse #1682).
    "cdpsvc.lgtvcommon.com"
};
// Blocking the Content Store's interface and recommendations breaks the
// store. Their documented variants are the country alone, in front.
const std::vector<std::string> kStoreHosts = {
    "app.lgwebostv.com", "lgrecommends.lgappstv.com"
};
const std::vector<std::string> kHomeHosts = {
    "cdplauncher.lgtvcommon.com", "homeprv.lgtvcommon.com",
    "nudge.lgtvcommon.com", "rdl.lgtvcommon.com", "recommend.lgtvcommon.com",
    "service.lgtvcommon.com", "wiseconfig.lgtvcommon.com"
};
const std::vector<std::string> kThinqHosts = {
    "connect-client.lgthinq.com", "common.lgthinq.com",
    "iotservice.lgthinq.com", "service.lgthinq.com", "op-lss.lgthinq.com"
};
// Home takes these in front as labels (aic.service.lgtvcommon.com); ThinQ and
// OCP take them joined with a hyphen (aic-connect-client.lgthinq.com).
const std::vector<std::string> kServicePrefixes = {"aic", "eic", "kic"};
// The TV sets its clock from the X-Server-Time header of these servers, not
// NTP (systemTimeSource "sdp": a C2 on webOS 9.2 and a C5 on webOS 11.2,
// measured by upstream Glasshouse), so they stay reachable until the clock is
// valid (see adBlockIsSdpName).
const std::vector<std::string> kSdpHosts = {
    "nextlgsdp.com", "us.nextlgsdp.com", "gb.nextlgsdp.com",
    "de.nextlgsdp.com", "eu.nextlgsdp.com",
    // The documented macro-regions, and WiseLG's RUC host.
    "af.nextlgsdp.com", "as.nextlgsdp.com", "la.nextlgsdp.com",
    "me.nextlgsdp.com", "na.nextlgsdp.com", "eu7.nextlgsdp.com",
    "ruc.tv.wiselg.com",
    // The content CDN on webOS 11 (sdx's server list, OLED77C5PUA 11.2.0), a
    // regional alias seen on a C4 (webOS 10.3.1) and one named in C5 firmware
    // strings (webOS 10.3.1, no traffic seen).
    "ngfts.tv.wiselg.com", "eic-gfts.tv.wiselg.com",
    "dev-ruc-ngfts.tv.wiselg.com"
};
// On webOS 11 LG's service platform is <country>.tv.wiselg.com (sign-in,
// set-up, logging, Home) and <region>.tv.wiselg.com (Content Store, search,
// app usage statistics, the diagnostics report upload): one host serves them
// all, so it can only go with the platform, and the clock comes from it too.
const std::vector<std::string> kSdpRegional = {
    "tv.wiselg.com", "nextlgsdp.com", "ibs.nextlgsdp.com",
    "ibsstat.nextlgsdp.com"
};
// The countries with a documented <country>7.nextlgsdp.com; none is guessed
// for the others (there is no de7 or gb7).
const std::vector<std::string> kSdpVariantCountries = {
    "au", "br", "cn", "hk", "id", "il", "jp", "kr", "my", "sg", "tw", "us",
    "vn", "za"
};
const std::vector<std::string> kUpdateHosts = {
    "snu.lge.com", "nsu.lge.com", "snu-dev.lge.com", "su-dev.lge.com",
    "su.lge.com", "su-ssl.lge.com", "ngfts.lge.com"
};
// LG Remote Support (remotediag), also in the Ads & telemetry tier: blocked
// with the updates whatever the ad-block level, as FW Block does.
const std::vector<std::string> kRemoteSupportHosts = {
    "rone-aic.lge.com", "rone-eic.lge.com", "rone-kic.lge.com",
    "rone-saic.lge.com", "rone-tv-aic.lge.com", "rone-tv-cic.lge.com",
    "rone-tv-eic.lge.com", "rone-tv-kic.lge.com", "rone-tv-saic.lge.com"
};
const std::vector<std::string> kCustomSinkAddresses = {
    "0.0.0.0", "127.0.0.1", "::", "::1"
};
const std::vector<std::string> kCustomExcludedNames = {
    "localhost", "localhost.localdomain", "local", "broadcasthost",
    "ip6-localhost", "ip6-loopback", "ip6-localnet", "ip6-mcastprefix",
    "ip6-allnodes", "ip6-allrouters", "ip6-allhosts", "0.0.0.0"
};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string trim(const std::string &value) {
    size_t start = 0;
    while (start < value.size() &&
           std::isspace(static_cast<unsigned char>(value[start])))
        ++start;
    size_t end = value.size();
    while (end > start &&
           std::isspace(static_cast<unsigned char>(value[end - 1])))
        --end;
    return value.substr(start, end - start);
}

bool contains(const std::vector<std::string> &values, const std::string &value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

void appendUnique(std::vector<std::string> &values, const std::string &value) {
    if (!contains(values, value))
        values.push_back(value);
}

bool validCountry(const std::string &country) {
    return country.size() == 2 &&
        std::isalpha(static_cast<unsigned char>(country[0])) &&
        std::isalpha(static_cast<unsigned char>(country[1]));
}

bool validDomainName(const std::string &name) {
    if (name.empty() || name.size() > 253 || name[0] == '.' || name[name.size() - 1] == '.')
        return false;
    size_t start = 0;
    while (start < name.size()) {
        const size_t end = name.find('.', start);
        const size_t labelEnd = end == std::string::npos ? name.size() : end;
        if (labelEnd == start)
            return false;
        const auto validEdge = [](unsigned char c) {
            return std::isalnum(c) || c == '_';
        };
        if (!validEdge(static_cast<unsigned char>(name[start])) ||
            !validEdge(static_cast<unsigned char>(name[labelEnd - 1])))
            return false;
        for (size_t i = start + 1; i + 1 < labelEnd; ++i) {
            const unsigned char c = static_cast<unsigned char>(name[i]);
            if (!(std::isalnum(c) || c == '_' || c == '-'))
                return false;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    if (name.find('.') == std::string::npos)
        return false;
    const size_t lastDot = name.rfind('.');
    if (lastDot + 1 < name.size() &&
        std::all_of(name.begin() + static_cast<std::ptrdiff_t>(lastDot + 1),
                    name.end(), [](unsigned char c) { return std::isdigit(c); }))
        return false;
    return true;
}

bool isUnder(const std::string &name, const std::string &suffix) {
    return name == suffix ||
        (name.size() > suffix.size() &&
         name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0 &&
         name[name.size() - suffix.size() - 1] == '.');
}

bool isSdpName(const std::string &name) {
    return isUnder(name, "nextlgsdp.com") || isUnder(name, "tv.wiselg.com");
}

// The TV's country where it is known, otherwise the countries LG is seen using.
std::vector<std::string> countryPrefixes(const std::string &countryValue) {
    const std::string country = lower(countryValue);
    return validCountry(country) ? std::vector<std::string>{country}
                                 : kFallbackCountries;
}

std::vector<std::string> regionPrefixes(const std::string &country) {
    std::vector<std::string> prefixes = kRegionPrefixes;
    for (const std::string &prefix : countryPrefixes(country))
        appendUnique(prefixes, prefix);
    return prefixes;
}

// Each name bare and then with each prefix in front, once each.
void appendWithPrefixes(std::vector<std::string> &result,
                        const std::vector<std::string> &names,
                        const std::vector<std::string> &prefixes,
                        char separator = '.') {
    for (const std::string &name : names) {
        appendUnique(result, name);
        for (const std::string &prefix : prefixes)
            appendUnique(result, prefix + separator + name);
    }
}

// The hosts that wait for the clock: the SDP servers, regions and country
// variants that go with the TV's country.
std::vector<std::string> sdpHosts(const std::string &country) {
    std::vector<std::string> result = kSdpHosts;
    appendWithPrefixes(result, kSdpRegional, regionPrefixes(country));
    for (const std::string &prefix : countryPrefixes(country))
        if (contains(kSdpVariantCountries, prefix))
            appendUnique(result, prefix + "7.nextlgsdp.com");
    return result;
}

// A dotted IPv4 address, or false.
bool parseIp4(const std::string &text, unsigned &address) {
    unsigned long long result = 0;
    size_t parts = 0;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t dot = text.find('.', start);
        const std::string part = text.substr(
            start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty() || part.size() > 3 ||
            !std::all_of(part.begin(), part.end(), [](unsigned char c) {
                return std::isdigit(c) != 0;
            }))
            return false;
        const unsigned long value = std::stoul(part);
        if (value > 255)
            return false;
        result = result * 256 + value;
        ++parts;
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    if (parts != 4)
        return false;
    address = static_cast<unsigned>(result);
    return true;
}

void sinkhole(std::ostringstream &output, const std::string &host) {
    output << "0.0.0.0\t" << host << "\n::\t" << host << '\n';
}
} // namespace

AdBlockParseResult parseAdBlockCustomHosts(const std::string &text) {
    AdBlockParseResult result;
    std::vector<std::string> seen;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        std::string line = text.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        const size_t comment = line.find('#');
        if (comment != std::string::npos)
            line.erase(comment);
        line = trim(line);
        if (!line.empty()) {
            std::istringstream words(line);
            std::vector<std::string> parts;
            std::string part;
            while (words >> part)
                parts.push_back(part);
            if (!parts.empty()) {
                const std::string address = parts[0];
                const bool ipv4Address = std::all_of(
                    address.begin(), address.end(), [](unsigned char c) {
                        return std::isdigit(c) || c == '.';
                    });
                const bool ipv6Address = address.find(':') != std::string::npos;
                if (ipv4Address || ipv6Address) {
                    if (!contains(kCustomSinkAddresses, address)) {
                        ++result.skipped;
                        parts.clear();
                    } else {
                        parts.erase(parts.begin());
                    }
                } else if (parts.size() > 1) {
                    ++result.skipped;
                    parts.clear();
                }
                for (std::string name : parts) {
                    name = lower(name);
                    if (!name.empty() && name[name.size() - 1] == '.')
                        name.erase(name.size() - 1);
                    if (contains(kCustomExcludedNames, name) || contains(seen, name))
                        continue;
                    if (!validDomainName(name)) {
                        ++result.skipped;
                        continue;
                    }
                    seen.push_back(name);
                    result.names.push_back(name);
                }
            }
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return result;
}

bool adBlockIsSdpName(const std::string &name) { return isSdpName(name); }

bool adBlockBlocksClockServer(const std::vector<std::string> &blocked,
                              const std::string &country) {
    for (const std::string &prefix : countryPrefixes(country))
        if (contains(blocked, prefix + ".nextlgsdp.com") ||
            contains(blocked, prefix + ".tv.wiselg.com"))
            return true;
    return false;
}

std::vector<std::string> adBlockAds(const std::string &country) {
    std::vector<std::string> result = kAdHosts;
    appendWithPrefixes(result, kRegionalNames, regionPrefixes(country));
    appendWithPrefixes(result, kAdMacroRegionNames, kAdMacroRegions);
    return result;
}

std::vector<std::string> adBlockPlatform(const std::string &country,
                                         const std::string &serverHost,
                                         bool sdpGraceActive) {
    std::vector<std::string> result = kPlatformHosts;
    appendWithPrefixes(result, kPlatformRegional, regionPrefixes(country));
    appendWithPrefixes(result, kStoreHosts, countryPrefixes(country));
    appendWithPrefixes(result, kHomeHosts, kServicePrefixes);
    appendWithPrefixes(result, {"ocp.lgtviot.com"}, kServicePrefixes, '-');
    appendWithPrefixes(result, kThinqHosts, kServicePrefixes, '-');
    std::vector<std::string> later = sdpHosts(country);
    // The Content Store's host: on webOS 11 it is one of the clock servers.
    if (!serverHost.empty())
        appendUnique(isSdpName(serverHost) ? later : result, serverHost);
    if (!sdpGraceActive)
        for (const std::string &host : later)
            appendUnique(result, host);
    return result;
}

std::vector<std::string> adBlockManagedNames(const std::string &country,
                                             const std::string &serverHost) {
    std::vector<std::string> result = adBlockAds(country);
    for (const std::string &host : adBlockPlatform(country, serverHost, false))
        appendUnique(result, host);
    for (const std::string &host : kUpdateHosts)
        appendUnique(result, host);
    return result;
}

std::vector<std::string> adBlockOwnList(const std::string &mode,
                                        const std::string &country,
                                        const std::string &serverHost,
                                        bool sdpGraceActive) {
    if (mode == "off")
        return {};
    std::vector<std::string> result = adBlockAds(country);
    if (mode == "full") {
        const std::vector<std::string> platform =
            adBlockPlatform(country, serverHost, sdpGraceActive);
        for (const std::string &host : platform)
            appendUnique(result, host);
    }
    // The ads tier has one name under the clock servers' domain too.
    if (sdpGraceActive)
        result.erase(std::remove_if(result.begin(), result.end(), isSdpName),
                     result.end());
    return result;
}

std::vector<std::string> adBlockList(const std::string &mode,
                                    const std::string &country,
                                    const std::string &serverHost,
                                    bool sdpGraceActive,
                                    const AdBlockCustomList *custom) {
    std::vector<std::string> own =
        adBlockOwnList(mode, country, serverHost, sdpGraceActive);
    if (mode == "off" || !custom || !custom->enabled ||
        (custom->mode != "add" && custom->mode != "replace"))
        return own;
    std::vector<std::string> customNames;
    for (const std::string &name : custom->names)
        if (!sdpGraceActive || !isSdpName(name))
            appendUnique(customNames, name);
    if (custom->mode == "replace")
        return customNames;
    for (const std::string &name : customNames)
        appendUnique(own, name);
    return own;
}

bool adBlockIsLegacyLookupLine(const std::string &line) {
    std::istringstream words(line);
    std::string first, second, extra;
    unsigned address = 0;
    return (words >> first >> second) && !(words >> extra) && first == second &&
           parseIp4(first, address);
}

std::vector<std::string> adBlockForeignHostsLines(
    const std::string &text, const std::vector<std::string> &managedNames) {
    // In the table's own file its sinkholes are its own until the header of the
    // kept lines, and another tool's after it. In any other file every sinkhole
    // is that tool's: Life's Good Without Spying and LG App Update Blocker write
    // nothing else, and they must outlive the table being rewritten.
    const bool tableText = text.find(kMarker) != std::string::npos ||
                           text.find(kLegacyMarker) != std::string::npos;
    bool othersSinkholes = !tableText;
    std::vector<std::string> kept;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        const std::string line = trim(text.substr(
            start, end == std::string::npos ? std::string::npos : end - start));
        if (line == kKeptHeader)
            othersSinkholes = true;
        if (!line.empty() && line[0] != '#') {
            std::istringstream words(line);
            std::vector<std::string> parts;
            std::string part;
            while (words >> part)
                parts.push_back(part);
            const bool sinkholeLine =
                (line.size() > 7 && line.compare(0, 7, "0.0.0.0") == 0 &&
                 std::isspace(static_cast<unsigned char>(line[7]))) ||
                (line.size() > 2 && line.compare(0, 2, "::") == 0 &&
                 std::isspace(static_cast<unsigned char>(line[2])));
            if (sinkholeLine) {
                // Kept even where a tier blocks the same name: the tool's line
                // has to outlive the tier being switched off.
                if (othersSinkholes)
                    appendUnique(kept, line);
            } else if (line.find("localhost") == std::string::npos &&
                       line.find("ip6-") == std::string::npos &&
                       !adBlockIsLegacyLookupLine(line)) {
                bool isManaged = false;
                for (size_t i = 1; i < parts.size() && !isManaged; ++i)
                    isManaged = contains(managedNames, lower(parts[i]));
                if (!isManaged)
                    appendUnique(kept, line);
            }
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return kept;
}

std::string adBlockHostsTable(const std::string &mode,
                              const std::string &country,
                              const std::string &serverHost,
                              bool sdpGraceActive,
                              bool tvUpdatesBlocked,
                              const AdBlockCustomList *custom,
                              const std::vector<std::string> &foreignLines) {
    std::ostringstream output;
    output << "127.0.0.1\tlocalhost.localdomain\tlocalhost\n"
           << "::1\tlocalhost ip6-localhost ip6-loopback\n"
           << "fe00::0\tip6-localnet\n"
           << "ff00::0\tip6-mcastprefix\n"
           << "ff02::1\tip6-allnodes\n"
           << "ff02::2\tip6-allrouters\n\n"
           << kMarker << '\n';
    const std::vector<std::string> listed = adBlockList(
        mode, country, serverHost, sdpGraceActive, custom);
    for (const std::string &host : listed)
        sinkhole(output, host);
    if (tvUpdatesBlocked) {
        output << "\n# TV software updates, blocked by the flag the Homebrew Channel also uses\n";
        for (const std::string &host : kUpdateHosts)
            sinkhole(output, host);
        for (const std::string &host : kRemoteSupportHosts)
            if (std::find(listed.begin(), listed.end(), host) == listed.end())
                sinkhole(output, host);
    }
    if (!foreignLines.empty()) {
        output << "\n" << kKeptHeader << "\n";
        for (const std::string &line : foreignLines)
            output << line << '\n';
    }
    output << '\n';
    return output.str();
}

std::vector<std::string> adBlockExportNames(const std::string &mode,
                                            const std::string &country,
                                            const std::string &serverHost,
                                            const AdBlockCustomList *custom,
                                            bool tvUpdatesBlocked) {
    std::vector<std::string> names = adBlockList(mode, country, serverHost, false, custom);
    if (tvUpdatesBlocked) {
        for (const std::string &host : kUpdateHosts)
            appendUnique(names, host);
        for (const std::string &host : kRemoteSupportHosts)
            appendUnique(names, host);
    }
    return names;
}

const std::vector<std::string> &adBlockUpdateHosts() {
    return kUpdateHosts;
}

const std::vector<std::string> &adBlockRemoteSupportHosts() {
    return kRemoteSupportHosts;
}

std::string adBlockExport(const std::string &format,
                          const std::vector<std::string> &names) {
    std::string comment, prefix, suffix;
    if (format == "hosts") {
        comment = "# ";
        prefix = "0.0.0.0 ";
    } else if (format == "pihole") {
        comment = "# ";
    } else if (format == "adguard") {
        comment = "! ";
        prefix = "||";
        suffix = "^";
    } else {
        return std::string();
    }
    std::ostringstream output;
    output << comment << "Native Tv block list: " << names.size() << " names\n";
    // A router or AdGuard rule also matches subdomains, which the TV's own hosts
    // table does not; the names already include the regional ones.
    for (const std::string &name : names)
        output << prefix << name << suffix << '\n';
    return output.str();
}

} // namespace service
} // namespace nativetv
