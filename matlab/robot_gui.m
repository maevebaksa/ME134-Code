function robot_gui(ip, port)
% ROBOT_GUI  Control the flapping robot over Wi-Fi UDP.
%   robot_gui                       % uses defaults below, edit IP in the window
%   robot_gui("192.168.0.50", 4210)
%
% Buttons send flap / standby / sleep / wake. Sliders set strength, frequency and
% left/right bias live. Commands to a sleeping robot are repeated every 150 ms until it
% answers (it only listens briefly every poll interval), so "Wake" can take up to the
% poll time (default 10 s).

if nargin < 1, ip = "192.168.0.110"; end
if nargin < 2, port = 4210; end

u = udpport("datagram");

fig = uifigure("Name", "Flapper control", "Position", [100 100 420 560], ...
    "CloseRequestFcn", @(~,~) closeAll());
g = uigridlayout(fig, [9 4]);
g.RowHeight = {30, 40, 40, 30, 30, 30, 30, 30, '1x'};
g.ColumnWidth = {80, '1x', '1x', '1x'};

uilabel(g, "Text", "Robot IP");
ipField = uieditfield(g, "text", "Value", char(ip));
ipField.Layout.Column = [2 3];
portField = uieditfield(g, "numeric", "Value", port, "RoundFractionalValues", true);

btnFlap    = mkBtn(2, 1, "FLAP",    "flap",    [0.30 0.69 0.31]);
btnStandby = mkBtn(2, 2, "STANDBY", "standby", [0.96 0.76 0.05]);
btnSleep   = mkBtn(2, 3, "SLEEP",   "sleep",   [0.38 0.49 0.55]);
btnWake    = mkBtn(2, 4, "WAKE",    "wake",    [0.13 0.59 0.95]);
btnFlap.Layout.Column = 1;  btnStandby.Layout.Column = 2;
btnSleep.Layout.Column = 3; btnWake.Layout.Column = 4;
% second button row: left / center / right / status
bLeft   = mkBtn(3, 1, "< LEFT",  "left 40",  [0.9 0.9 0.9]);
bCenter = mkBtn(3, 2, "CENTER",  "center",   [0.9 0.9 0.9]);
bRight  = mkBtn(3, 3, "RIGHT >", "right 40", [0.9 0.9 0.9]);
bStatus = mkBtn(3, 4, "Status",  "status",   [0.9 0.9 0.9]);

biasSl = mkSlider(4, "Bias L/R", [-100 100], 0, "bias %d");
strSl  = mkSlider(5, "Strength", [0 100], 45, "strength %d");
frqSl  = mkSlider(6, "Freq (Hz)", [0.5 10], 2.5, "freq %.1f");

uilabel(g, "Text", "Bias mode");
modeDd = uidropdown(g, "Items", ["time", "amp"], "Value", "time", ...
    "ValueChangedFcn", @(s,~) send("mode " + s.Value, 2));
modeDd.Layout.Column = [2 3];
saveBtn = uibutton(g, "Text", "Save to robot", "ButtonPushedFcn", @(~,~) send("save", 2));

uilabel(g, "Text", "Poll (s)");
pollField = uieditfield(g, "numeric", "Value", 10, "Limits", [1 3600], ...
    "ValueChangedFcn", @(s,~) send("poll " + round(s.Value), 2));
pollField.Layout.Column = 2;
portalBtn = uibutton(g, "Text", "Open Wi-Fi portal", "ButtonPushedFcn", @(~,~) send("portal", 2));
portalBtn.Layout.Column = [3 4];

logBox = uitextarea(g, "Editable", "off");
logBox.Layout.Row = 9; logBox.Layout.Column = [1 4];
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
        if any(startsWith(cmd, ["flap", "standby", "wake"])), t = 30; else, t = 2; end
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
                addLog("< " + string(char(d.Data)));
                return
            end
            drawnow;
            if ~isvalid(fig), return; end
        end
        addLog("  no reply (asleep and out of poll window, wrong IP, or off)");
    end

    function addLog(msg)
        logBox.Value = [logBox.Value; {char(datestr(now, "HH:MM:SS") + "  " + msg)}]; %#ok<DATST,TNOW1>
        scroll(logBox, "bottom");
    end

    function closeAll()
        delete(fig);
    end
end
