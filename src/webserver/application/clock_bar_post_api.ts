import type { EntityStateFeature } from "./entity_state";
import type { ApplicationApiFeature } from "./api";
export interface ClockBarPostApiFeature {
    postClockBrightnessDay(value?: any): void;
    postClockBrightnessNight(value?: any): void;
    postClockScreensaver(on?: any): any;
    postClockDate(on?: any): any;
    postClockBar(on?: any): void;

    postClockBarTime(on?: any): void;
    postClockBarNightMode(on?: any): void;
    postClockBarSeconds(on?: any): void;
    postClockBarAmPm(on?: any): void;
    postClockBarNowPlaying(on?: any): void;
    postClockBarWeather(on?: any): void;
    postClockBarTimeCentered(on?: any): void;
    // Phase P8.
    postPullDownSettings(on?: any): void;
    postDisplayWarmth(value?: any): void;
    postDisplayWarmthFollow(on?: any): void;
    postDisplayBrightnessFollow(on?: any): void;
    postNowPlayingAutoOpen(on?: any): void;
    postNetworkStatusIcon(on?: any): void;
    postBatteryStatus(on?: any): void;

    postSubpageChevron(on?: any): void;
    postCardContentCentered(on?: any): void;
    postReturnHomeOnAppSwitch(on?: any): void;
    postSubpageTitleBar(on?: any): void;
}

export function createClockBarPostApiFeature(
    entityState: Pick<EntityStateFeature, "entityName" | "entityObjectIds">,
    requestApi: Pick<ApplicationApiFeature, "post" | "postOptional" | "postNumberWithObjectIds" | "postSwitchWithObjectIds">,
): ClockBarPostApiFeature {
    const { entityName, entityObjectIds } = entityState;
    const { post, postOptional, postNumberWithObjectIds, postSwitchWithObjectIds } = requestApi;
    // ── Clock Bar Post API ────────────────────────────────────────────────
    function postClockBrightnessDay(this: any, value?: any) {
        postNumberWithObjectIds(entityName("screen_saver_daytime_clock_brightness"), entityObjectIds("screen_saver_daytime_clock_brightness"), value);
    }
    function postClockBrightnessNight(this: any, value?: any) {
        postNumberWithObjectIds(entityName("screen_saver_nighttime_clock_brightness"), entityObjectIds("screen_saver_nighttime_clock_brightness"), value);
    }
    function postClockScreensaver(this: any, on?: any) {
        return postSwitchWithObjectIds(entityName("screen_saver_clock"), entityObjectIds("screen_saver_clock"), on);
    }
    function postClockDate(on?: any) {
        return postSwitchWithObjectIds(entityName("screen_saver_show_date"), entityObjectIds("screen_saver_show_date"), on);
    }
    var CLOCK_BAR_UNAVAILABLE: any = "Clock bar setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBar(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar"), entityObjectIds("screen_clock_bar"), on, CLOCK_BAR_UNAVAILABLE);
    }

    var CLOCK_BAR_TIME_UNAVAILABLE: any = "Clock bar time setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarTime(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_time"), entityObjectIds("screen_clock_bar_time"), on, CLOCK_BAR_TIME_UNAVAILABLE);
    }
    var CLOCK_BAR_NIGHT_MODE_UNAVAILABLE: any = "Clock bar night mode icon setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarNightMode(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_night_mode"), entityObjectIds("screen_clock_bar_night_mode"), on, CLOCK_BAR_NIGHT_MODE_UNAVAILABLE);
    }
    var CLOCK_BAR_SECONDS_UNAVAILABLE: any = "Clock bar seconds setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarSeconds(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_seconds"), entityObjectIds("screen_clock_bar_seconds"), on, CLOCK_BAR_SECONDS_UNAVAILABLE);
    }
    var CLOCK_BAR_AM_PM_UNAVAILABLE: any = "Clock bar AM / PM setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarAmPm(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_am_pm"), entityObjectIds("screen_clock_bar_am_pm"), on, CLOCK_BAR_AM_PM_UNAVAILABLE);
    }
    var CLOCK_BAR_NOW_PLAYING_UNAVAILABLE: any = "Clock bar now-playing icon setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarNowPlaying(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_now_playing"), entityObjectIds("screen_clock_bar_now_playing"), on, CLOCK_BAR_NOW_PLAYING_UNAVAILABLE);
    }
    var CLOCK_BAR_WEATHER_UNAVAILABLE: any = "Clock bar weather setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarWeather(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_weather"), entityObjectIds("screen_clock_bar_weather"), on, CLOCK_BAR_WEATHER_UNAVAILABLE);
    }
    var CLOCK_BAR_TIME_CENTERED_UNAVAILABLE: any = "Centre the time setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postClockBarTimeCentered(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_clock_bar_time_centered"), entityObjectIds("screen_clock_bar_time_centered"), on, CLOCK_BAR_TIME_CENTERED_UNAVAILABLE);
    }
    var NOW_PLAYING_AUTO_OPEN_UNAVAILABLE: any = "Spotify pop-up setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postNowPlayingAutoOpen(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("now_playing_auto_open"), entityObjectIds("now_playing_auto_open"), on, NOW_PLAYING_AUTO_OPEN_UNAVAILABLE);
    }
    var NETWORK_STATUS_ICON_UNAVAILABLE: any = "Network status icon setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postNetworkStatusIcon(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_network_status_icon"), entityObjectIds("screen_network_status_icon"), on, NETWORK_STATUS_ICON_UNAVAILABLE);
    }
    var BATTERY_STATUS_UNAVAILABLE: any = "Battery status setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postBatteryStatus(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_battery_status"), entityObjectIds("screen_battery_status"), on, BATTERY_STATUS_UNAVAILABLE);
    }


    var SUBPAGE_CHEVRON_UNAVAILABLE: any = "Subpage chevron setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postSubpageChevron(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_subpage_chevron"), entityObjectIds("screen_subpage_chevron"), on, SUBPAGE_CHEVRON_UNAVAILABLE);
    }
    var CARD_CONTENT_CENTERED_UNAVAILABLE: any = "Centre card content setting is not available on this firmware. Update the device firmware, then reload this page.";
    function postCardContentCentered(this: any, on?: any) {
        postSwitchWithObjectIds(entityName("screen_card_content_centered"), entityObjectIds("screen_card_content_centered"), on, CARD_CONTENT_CENTERED_UNAVAILABLE);
    }
    function postSubpageTitleBar(on?: any) {
        postSwitchWithObjectIds(entityName("screen_subpage_title_bar"), entityObjectIds("screen_subpage_title_bar"), on,
            "App title bar setting is not available on this firmware. Update the device firmware, then reload this page.");
    }
    // Phase P8: the settings sheet's settings (the panel writes the same ones).
    const PULL_DOWN_UNAVAILABLE = "Pull-down settings are not available on this firmware. Update the device firmware, then reload this page.";
    const WARM_LIGHT_UNAVAILABLE = "Warm light is not available on this firmware. Update the device firmware, then reload this page.";
    const BRIGHTNESS_FOLLOW_UNAVAILABLE = "Matching the computer screen is not available on this firmware. Update the device firmware, then reload this page.";
    function postPullDownSettings(on?: any) {
        postSwitchWithObjectIds(entityName("screen_pull_down_settings"), entityObjectIds("screen_pull_down_settings"), on, PULL_DOWN_UNAVAILABLE);
    }
    function postDisplayWarmth(value?: any) {
        let level = Math.round(Number(value));
        if (!isFinite(level)) level = 0;
        level = Math.max(0, Math.min(100, level));
        postNumberWithObjectIds(entityName("display_warmth"), entityObjectIds("display_warmth"), level, WARM_LIGHT_UNAVAILABLE);
    }
    function postDisplayWarmthFollow(on?: any) {
        postSwitchWithObjectIds(entityName("display_warmth_follow"), entityObjectIds("display_warmth_follow"), on, WARM_LIGHT_UNAVAILABLE);
    }
    function postDisplayBrightnessFollow(on?: any) {
        postSwitchWithObjectIds(entityName("display_brightness_follow"), entityObjectIds("display_brightness_follow"), on, BRIGHTNESS_FOLLOW_UNAVAILABLE);
    }
    function postReturnHomeOnAppSwitch(on?: any) {
        postSwitchWithObjectIds(entityName("companion_return_home_on_app_switch"), entityObjectIds("companion_return_home_on_app_switch"), on,
            "App subpage setting is not available on this firmware. Update the device firmware, then reload this page.");
    }
    return {
        postClockBrightnessDay,
        postClockBrightnessNight,
        postClockScreensaver,
        postClockDate,
        postClockBar,

        postClockBarTime,
        postClockBarNightMode,
        postClockBarSeconds,
        postClockBarAmPm,
        postClockBarNowPlaying,
        postClockBarWeather,
        postClockBarTimeCentered,
        postPullDownSettings,
        postDisplayWarmth,
        postDisplayWarmthFollow,
        postDisplayBrightnessFollow,
        postNowPlayingAutoOpen,
        postNetworkStatusIcon,
        postBatteryStatus,

        postSubpageChevron,
        postCardContentCentered,
        postReturnHomeOnAppSwitch,
        postSubpageTitleBar,
    };
}
