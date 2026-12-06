import { state } from "../state/app_instance";
import type { ClockBarController } from "../features/clock_bar_controller";
import type { UiRuntimeState } from "./state";
import type { CoreFeature } from "./core";

export interface ClockBarFeature {
    controllerState(): any;
    applyControllerState(next?: any): void;
    uiState(): any;
    setEnabled(enabled?: any): void;
    setNightModeEnabled(enabled?: any): void;
    visibleInPreview(): boolean;

    setItemVisible(item?: any, visible?: any): void;

    syncUi(): void;
}

export function createClockBarFeature(
    clockBarController: ClockBarController,
    runtime: UiRuntimeState,
    core: Pick<CoreFeature, "syncPreviewGridTop">,
    dependencies: {
        hideSettingsOverlay(): void;

        updateItemUi(): void;

        postTime(value: boolean): void;

        postNetworkStatus(value: boolean): void;
        renderSelectionBar(): void;
        updateNetworkPreview(): void;

    },
): ClockBarFeature {
    const { syncPreviewGridTop } = core;
    const els = runtime.els;
    // ── Clock Bar State ───────────────────────────────────────────────────
    var clockBarControllerInstance: ClockBarController = clockBarController;
    function clockBarControllerState(this: any) {
        return {
            enabled: !!state.clockBarOn,
            timeEnabled: !!state.clockBarTimeOn,
            nightModeEnabled: !!state.clockBarNightModeOn,
            selectedItem: state.clockBarSelectedItem || "",
        };
    }
    function applyClockBarControllerState(this: any, next?: any) {
        state.clockBarOn = next.enabled;
        state.clockBarTimeOn = next.timeEnabled;
        state.clockBarNightModeOn = next.nightModeEnabled;
        state.clockBarSelectedItem = next.selectedItem;
    }
    function clockBarUiState(this: any) {
        return clockBarControllerInstance.uiState(clockBarControllerState());
    }
    function setClockBarEnabled(this: any, enabled?: any) {
        var current: any = clockBarControllerState();
        var next: any = clockBarControllerInstance.setEnabled(current, enabled);
        // The editor belongs to the selected preview item. Close it before the
        // controller removes that selection, otherwise its modal can outlive
        // the Clock Bar that contained the item.
        if (!next.enabled && current.selectedItem)
            dependencies.hideSettingsOverlay();
        applyClockBarControllerState(next);
    }
    function setNightModeEnabled(enabled?: any) {
        applyClockBarControllerState(clockBarControllerInstance.setNightModeEnabled(clockBarControllerState(), enabled));
    }
    function clockBarVisibleInPreview(this: any) {
        return (state.editingSubpage == null || state.homePageKeys.includes(state.editingSubpage)) &&
            clockBarUiState().previewVisible;
    }

    function setClockBarItemVisible(this: any, item?: any, visible?: any) {
        visible = !!visible;
        if (item === "time") {
            state.clockBarTimeOn = visible;
            dependencies.postTime(state.clockBarTimeOn);
        }
        else if (item === "network") {
            state.networkStatusOn = visible;
            dependencies.postNetworkStatus(state.networkStatusOn);
        }
        syncClockBarUi();

    }

    function syncClockBarUi(this: any) {
        var before: any = clockBarControllerState();
        applyClockBarControllerState(clockBarControllerInstance.reconcile(before));
        var uiState: any = clockBarUiState();
        var visible: any = clockBarVisibleInPreview();
        if (!visible && before.selectedItem) {
            dependencies.hideSettingsOverlay();
        }
        syncPreviewGridTop();
        if (els.topbar)
            els.topbar.className = "sp-topbar" + (visible ? "" : " sp-hidden");
        if (els.setSubpageTitleBar) els.setSubpageTitleBar.checked = state.subpageTitleBarOn;
        if (els.setSubpageTitleBarRow) {
            els.setSubpageTitleBarRow.hidden = !!state.clockBarOn;
            els.setSubpageTitleBarRow.classList.toggle("sp-hidden", !!state.clockBarOn);
        }
        if (els.setClockBarToggle)
            els.setClockBarToggle.checked = uiState.previewVisible;
        if (els.setClockBarTimeToggle)
            els.setClockBarTimeToggle.checked = !!state.clockBarTimeOn;
        if (els.setClockBarSecondsToggle)
            els.setClockBarSecondsToggle.checked = !!state.clockBarSecondsOn;
        if (els.setClockBarAmPmToggle)
            els.setClockBarAmPmToggle.checked = !!state.clockBarAmPmOn;
        if (els.setClockBarNowPlayingToggle)
            els.setClockBarNowPlayingToggle.checked = !!state.clockBarNowPlayingOn;
        if (els.setClockBarWeatherToggle)
            els.setClockBarWeatherToggle.checked = !!state.clockBarWeatherOn;
        if (els.setClockBarTimeCenteredToggle)
            els.setClockBarTimeCenteredToggle.checked = !!state.clockBarTimeCenteredOn;
        if (els.setNowPlayingAutoOpenToggle)
            els.setNowPlayingAutoOpenToggle.checked = !!state.nowPlayingAutoOpenOn;
        // Phase P8: pull-down settings, warm light, following the computer.
        if (els.setPullDownSettingsToggle)
            els.setPullDownSettingsToggle.checked = !!state.pullDownSettingsOn;
        if (els.setBrightnessFollowToggle)
            els.setBrightnessFollowToggle.checked = !!state.displayBrightnessFollowOn;
        if (els.setWarmthFollowToggle)
            els.setWarmthFollowToggle.checked = !!state.displayWarmthFollowOn;
        if (els.setWarmthRange && els.setWarmthRange.ownerDocument.activeElement !== els.setWarmthRange) {
            els.setWarmthRange.value = String(state.displayWarmth || 0);
            if (els.setWarmthVal) els.setWarmthVal.textContent = (state.displayWarmth || 0) + "%";
        }
        if (els.setWarmthRange)
            els.setWarmthRange.disabled = !!state.displayWarmthFollowOn;
        if (els.setNetworkStatusToggle) {
            els.setNetworkStatusToggle.checked = !!state.networkStatusOn;
        }

        if (els.setBatteryStatusToggle) {
            els.setBatteryStatusToggle.checked = !!state.batteryStatusOn;
        }
        if (els.setClockBarBadge) {
            els.setClockBarBadge.className = "sp-card-badge" + (uiState.badgeVisible ? "" : " sp-hidden");
        }
        if (els.setBatteryStatusBadge) {
            els.setBatteryStatusBadge.className = "sp-card-badge" + (state.batteryStatusOn ? "" : " sp-hidden");
        }

        if (els.setSubpageChevronToggle) {
            els.setSubpageChevronToggle.checked = !!state.subpageChevronsOn;
        }
        if (els.setCardContentCenteredToggle)
            els.setCardContentCenteredToggle.checked = !!state.cardContentCenteredOn;
        dependencies.updateItemUi();
        dependencies.renderSelectionBar();
        dependencies.updateNetworkPreview();

    }
    return {
        controllerState: clockBarControllerState,
        applyControllerState: applyClockBarControllerState,
        uiState: clockBarUiState,
        setEnabled: setClockBarEnabled,
        setNightModeEnabled,
        visibleInPreview: clockBarVisibleInPreview,

        setItemVisible: setClockBarItemVisible,

        syncUi: syncClockBarUi,
    };
}
