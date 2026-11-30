function robot_gui(ip, port)
% ROBOT_GUI  Control the flapping robot over Wi-Fi UDP.
%   robot_gui                       % uses defaults below, edit IP in the window
%   robot_gui("192.168.0.110", 4210)
%
% Control mode (top row): UDP = manual control from this window, camera OFF (lowest power);
% YELLOW = the robot follows a yellow square (bigger = slower tail, fills the view = stop);
% APRILTAG = the tag ID in view picks the action (1 flap, 2 right, 3 left, 4 stop).
% VIDEO opens the robot's live video page in your browser (camera modes only).
%
% Flap / standby / sleep / wake, sliders for strength, frequency and left/right bias. Commands to a sleeping
% robot are repeated every 150 ms until it answers (it only listens briefly every poll interval), so "Wake"
% can take up to the poll time (default 10 s).

if nargin < 1, ip = "192.168.0.110"; end
if nargin < 2, port = 4210; end

u = udpport("datagram");

fig = uifigure("Name", "Flapper control", "Position", [100 100 440 640], ...
    "CloseRequestFcn", @(~,~) closeAll());
g = uigridlayout(fig, [10 4]);
g.RowHeight = {30, 40, 40, 40, 30, 30, 30, 30, 30, '1x'};
g.ColumnWidth = {80, '1x', '1x', '1x'};

uilabel(g, "Text", "Robot IP");
ipField = uieditfield(g, "text", "Value", char(ip));
ipField.Layout.Column = [2 3];
portField = uieditfield(g, "numeric", "Value", port, "RoundFractionalValues", true);

% row 2: control mode
mkBtn(2, 1, "UDP",      "udp",    [0.38 0.49 0.55]);
mkBtn(2, 2, "YELLOW",   "yellow", [0.98 0.80 0.10]);
mkBtn(2, 3, "APRILTAG", "tag",    [0.30 0.69 0.31]);
vidBtn = uibutton(g, "Text", "VIDEO", "FontWeight", "bold", "BackgroundColor", [0.13 0.59 0.95], ...
    "ButtonPushedFcn", @(~,~) openVideo());
vidBtn.Layout.Row = 2; vidBtn.Layout.Column = 4;

% row 3: manual states
mkBtn(3, 1, "FLAP",    "flap",    [0.30 0.69 0.31]);
mkBtn(3, 2, "STANDBY", "standby", [0.96 0.76 0.05]);
mkBtn(3, 3, "SLEEP",   "sleep",   [0.38 0.49 0.55]);
mkBtn(3, 4, "WAKE",    "wake",    [0.13 0.59 0.95]);
% row 4: steering / status
mkBtn(4, 1, "< LEFT",  "left 40",  [0.9 0.9 0.9]);
mkBtn(4, 2, "CENTER",  "center",   [0.9 0.9 0.9]);
mkBtn(4, 3, "RIGHT >", "right 40", [0.9 0.9 0.9]);
mkBtn(4, 4, "Status",  "status",   [0.9 0.9 0.9]);

mkSlider(5, "Bias L/R", [-100 100], 0, "bias %d");
mkSlider(6, "Strength", [0 100], 45, "strength %d");
mkSlider(7, "Freq (Hz)", [0.5 10], 2.5, "freq %.1f");

lbl = uilabel(g, "Text", "Bias mode"); lbl.Layout.Row = 8;
modeDd = uidropdown(g, "Items", ["time", "amp"], "Value", "time", ...
    "ValueChangedFcn", @(s,~) send("mode " + s.Value, 2));
modeDd.Layout.Row = 8; modeDd.Layout.Column = [2 3];
saveBtn = uibutton(g, "Text", "Save to robot", "ButtonPushedFcn", @(~,~) send("save", 2));
saveBtn.Layout.Row = 8; saveBtn.Layout.Column = 4;

lbl = uilabel(g, "Text", "Poll (s)"); lbl.Layout.Row = 9;
pollField = uieditfield(g, "numeric", "Value", 10, "Limits", [1 3600], ...
    "ValueChangedFcn", @(s,~) send("poll " + round(s.Value), 2));
pollField.Layout.Row = 9; pollField.Layout.Column = 2;
portalBtn = uibutton(g, "Text", "Open Wi-Fi portal", "ButtonPushedFcn", @(~,~) send("portal", 2));
portalBtn.Layout.Row = 9; portalBtn.Layout.Column = [3 4];

logBox = uitextarea(g, "Editable", "off");
logBox.Layout.Row = 10; logBox.Layout.Column = [1 4];
addLog("Ready. Robot at " + ip + ":" + port);

    function b = mkBtn(row, col, txt, cmd, color)
        b = uibutton(g, "Text", txt, "FontWeight", "bold", "BackgroundColor", color, ...
            "ButtonPushedFcn", @(~,~) send(cmd, retryFor(cmd)));
        b.Layout.Row = row; b.Layout.Column = col;
    end

    function s = mkSlider(row, name, lim, val, fmt)
        l = uilabel(g, "Text", name); l.Layout.Row = row; l.Layout.Column = 1;
        s = uislider(g, "Limits", lim, "Value", val, ...
            "ValueChangedFcn", @(src,~) send(sprintf(fmt, round2(src.Value, fmt)), 2));
        s.Layout.Row = row; s.Layout.Column = [2 4];
    end

    function v = round2(v, fmt)
        if contains(fmt, "%.1f"), v = round(v*10)/10; else, v = round(v); end
    end

    function t = retryFor(cmd)
        % commands that may need to catch a sleeping robot keep trying for a while
        if any(startsWith(cmd, ["flap", "standby", "wake", "udp", "yellow", "tag"])), t = 30; else, t = 2; end
    end

    function send(cmd, timeoutS)
        cmd = string(cmd);
        ipS = string(ipField.Value);
        portN = portField.Value;
        flush(u);
        addLog("> " + cmd);
        t0 = tic;
        while toc(t0) < timeoutS
            write(u, uint8(char(cmd)), "uint8", ipS, portN);
            pause(0.15);
            if u.NumDatagramsAvailable > 0
                d = read(u, 1, "uint8");
                reply = string(char(d.Data));
                addLog("< " + reply);
                showMode(reply);
                return
            end
            drawnow;
            if ~isvalid(fig), return; end
        end
        addLog("  no reply (asleep and out of poll window, wrong IP, or off)");
    end

    function showMode(reply)
        % "status" replies contain control=udp|yellow|tag; mode-switch replies say which mode they started
        tok = regexp(reply, "control=(\w+)", "tokens", "once");
        if ~isempty(tok)
            fig.Name = "Flapper control - " + upper(string(tok{1})) + " mode";
        elseif contains(reply, "UDP mode")
            fig.Name = "Flapper control - UDP mode";
        elseif contains(reply, "yellow mode")
            fig.Name = "Flapper control - YELLOW mode";
        elseif contains(reply, "tag mode")
            fig.Name = "Flapper control - APRILTAG mode";
        end
    end

    function openVideo()
        web("http://" + string(ipField.Value) + "/", "-browser");
        addLog("Opened http://" + string(ipField.Value) + "/ (works in YELLOW and APRILTAG modes)");
    end

    function addLog(msg)
        logBox.Value = [logBox.Value; {char(datestr(now, "HH:MM:SS") + "  " + msg)}]; %#ok<DATST,TNOW1>
        scroll(logBox, "bottom");
    end

    function closeAll()
        delete(fig);
    end
end
