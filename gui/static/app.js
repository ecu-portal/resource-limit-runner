/* Control panel logic. Every action ends in one POST to /api/run, which the
 * Python server turns into an invocation of the compiled bin/rlrun binary. */

const $ = (id) => document.getElementById(id);

const LIMIT_FIELDS = ["cpu", "mem", "nofile", "fsize", "wall", "label", "shell"];

function formatBytes(bytes) {
  if (bytes === null || bytes === undefined) return "-";
  if (bytes === 0) return "0 B";
  const units = ["B", "KiB", "MiB", "GiB"];
  let value = bytes;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return (unit === 0 ? value.toFixed(0) : value.toFixed(1)) + " " + units[unit];
}

function formatSeconds(value) {
  if (value === null || value === undefined) return "-";
  return value.toFixed(3) + " s";
}

function verdictClass(verdict) {
  if (verdict === "ok") return "ok";
  if (["cpu-limit", "memory-limit", "nofile-limit", "fsize-limit", "wall-timeout"].includes(verdict)) {
    return "warn";
  }
  return "bad";
}

function setStatus(available, version, path) {
  const dot = $("status-dot");
  const text = $("status-text");
  dot.classList.remove("ok", "bad");
  if (available) {
    dot.classList.add("ok");
    text.textContent = (version || "runner ready") + " \u00b7 " + path;
  } else {
    dot.classList.add("bad");
    text.textContent = "runner not built: run 'make' (" + path + ")";
  }
}

function showError(message) {
  const box = $("error");
  box.textContent = message;
  box.hidden = false;
}

function clearError() {
  $("error").hidden = true;
}

function fillForm(values) {
  $("command").value = values.command || "";
  const limits = values.limits || {};
  $("cpu").value = limits.cpu ?? "";
  $("mem").value = limits.mem ?? "";
  $("nofile").value = limits.nofile ?? "";
  $("fsize").value = limits.fsize ?? "";
  $("wall").value = values.wall ?? "";
  $("label").value = values.label ?? "";
  $("shell").checked = Boolean(values.shell);
}

function updateHint() {
  const anyLimit = ["cpu", "mem", "nofile", "fsize"].some((id) => $(id).value.trim() !== "");
  $("form-hint").textContent = anyLimit
    ? "The wall-clock guard is optional."
    : "Set at least one limit.";
}

function currentPayload() {
  return {
    command: $("command").value,
    cpu: $("cpu").value,
    mem: $("mem").value,
    nofile: $("nofile").value,
    fsize: $("fsize").value,
    wall: $("wall").value,
    label: $("label").value,
    shell: $("shell").checked,
  };
}

async function run() {
  clearError();
  const button = $("run-button");
  button.disabled = true;
  button.textContent = "Running...";
  try {
    const response = await fetch("/api/run", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(currentPayload()),
    });
    const data = await response.json();
    if (!response.ok) {
      showError(data.error || "the runner rejected the request");
      return;
    }
    if (!data.ok) {
      showError(data.error || "the command did not run");
      renderFailedAttempt(data.entry);
      return;
    }
    render(data.report);
    await loadHistory();
  } catch (error) {
    showError("could not reach the panel's server: " + error.message);
  } finally {
    button.disabled = false;
    button.textContent = "Run under limits";
  }
}

function renderFailedAttempt(entry) {
  $("empty-state").hidden = true;
  $("result").hidden = false;
  $("verdict-badge").textContent = "NOT RUN";
  $("verdict-badge").className = "badge bad";
  $("verdict-code").textContent = entry ? "exit " + entry.runner_exit_code : "";
  $("reason").textContent = entry ? entry.reason : "";
  ["m-status", "m-wall", "m-cpu", "m-rss", "m-vm", "m-fds"].forEach((id) => ($(id).textContent = "-"));
  $("command-line").textContent = entry ? ["rlrun"].concat(entry.argv || []).join(" ") : "";
  $("stdout-box").textContent = "";
  $("stderr-box").textContent = "";
}

function render(report) {
  const result = report.result;
  $("empty-state").hidden = true;
  $("result").hidden = false;

  const badge = $("verdict-badge");
  badge.textContent = result.headline;
  badge.className = "badge " + verdictClass(result.verdict);
  $("verdict-code").textContent = result.verdict + " \u00b7 exit " + result.exit_code;
  $("reason").textContent = result.reason;

  $("m-status").textContent = result.terminated_by_signal
    ? "killed by " + result.terminated_by_signal
    : "exit status " + result.child_exit_status;
  $("m-wall").textContent = formatSeconds(result.wall_seconds);
  $("m-cpu").textContent =
    formatSeconds(result.cpu_user_seconds + result.cpu_system_seconds) +
    " (user " + formatSeconds(result.cpu_user_seconds).replace(" s", "") +
    ", sys " + formatSeconds(result.cpu_system_seconds).replace(" s", "") + ")";
  $("m-rss").textContent = formatBytes(result.peak_rss_bytes);
  $("m-vm").textContent = result.peak_vm_bytes ? formatBytes(result.peak_vm_bytes) : "not sampled";
  $("m-fds").textContent = result.peak_open_fds ? String(result.peak_open_fds) : "-";

  $("command-line").textContent = "rlrun " + report.command.map(quote).join(" ");
  $("stdout-box").textContent = result.stdout || "(empty)";
  $("stderr-box").textContent = result.stderr || "(empty)";
}

function quote(part) {
  return /[^A-Za-z0-9_./=:-]/.test(part) ? "'" + part.replace(/'/g, "'\\''") + "'" : part;
}

async function loadPresets() {
  const response = await fetch("/api/presets");
  const data = await response.json();
  const holder = $("presets");
  holder.innerHTML = "";
  data.presets.forEach((preset) => {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "preset";
    button.innerHTML =
      escapeHtml(preset.name) + '<span class="expect">' + escapeHtml(preset.expect) + "</span>";
    button.title = preset.note;
    button.addEventListener("click", () => {
      fillForm(preset);
      run();
    });
    holder.appendChild(button);
  });
}

async function loadHistory() {
  const response = await fetch("/api/history");
  const data = await response.json();
  const body = $("history-body");
  if (!data.history.length) {
    body.innerHTML = '<tr><td colspan="6" class="hint">nothing yet</td></tr>';
    return;
  }
  body.innerHTML = "";
  data.history.forEach((entry) => {
    const row = document.createElement("tr");
    const limits = describeLimits(entry.argv || []);
    row.innerHTML =
      "<td>" + escapeHtml(entry.time) + "</td>" +
      "<td>" + escapeHtml(entry.command || "") + "</td>" +
      "<td>" + escapeHtml(limits) + "</td>" +
      "<td>" + escapeHtml(entry.headline || entry.verdict || "") + "</td>" +
      "<td>" + (entry.wall_seconds !== undefined ? entry.wall_seconds.toFixed(3) + " s" : "-") + "</td>" +
      "<td>" + (entry.cpu_seconds !== undefined ? entry.cpu_seconds.toFixed(3) + " s" : "-") + "</td>";
    row.addEventListener("click", () => {
      fillForm({
        command: entry.command,
        limits: limitsFromArgv(entry.argv || []),
        wall: valueAfter(entry.argv || [], "--wall"),
      });
    });
    body.appendChild(row);
  });
}

function valueAfter(argv, flag) {
  const index = argv.indexOf(flag);
  return index >= 0 && index + 1 < argv.length ? argv[index + 1] : "";
}

function limitsFromArgv(argv) {
  return {
    cpu: valueAfter(argv, "--cpu"),
    mem: valueAfter(argv, "--mem"),
    nofile: valueAfter(argv, "--nofile"),
    fsize: valueAfter(argv, "--fsize"),
  };
}

function describeLimits(argv) {
  const parts = [];
  const cpu = valueAfter(argv, "--cpu");
  const mem = valueAfter(argv, "--mem");
  const nofile = valueAfter(argv, "--nofile");
  const fsize = valueAfter(argv, "--fsize");
  if (cpu) parts.push("cpu " + cpu + "s");
  if (mem) parts.push("mem " + formatBytes(Number(mem)));
  if (nofile) parts.push("fds " + nofile);
  if (fsize) parts.push("file " + formatBytes(Number(fsize)));
  return parts.join(", ") || "-";
}

function escapeHtml(text) {
  return String(text)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

document.addEventListener("DOMContentLoaded", async () => {
  ["cpu", "mem", "nofile", "fsize"].forEach((id) =>
    $(id).addEventListener("input", updateHint)
  );

  $("run-form").addEventListener("submit", (event) => {
    event.preventDefault();
    run();
  });

  document.querySelectorAll(".tab").forEach((tab) => {
    tab.addEventListener("click", () => {
      document.querySelectorAll(".tab").forEach((other) => other.classList.remove("active"));
      tab.classList.add("active");
      $("stdout-box").hidden = tab.dataset.target !== "stdout-box";
      $("stderr-box").hidden = tab.dataset.target !== "stderr-box";
    });
  });

  try {
    const health = await fetch("/api/health").then((response) => response.json());
    setStatus(health.available, health.version, health.runner);
    if (!health.available) {
      showError("bin/rlrun is not built yet: run 'make' in the project folder.");
    }
  } catch (error) {
    setStatus(false, "", "unknown");
  }

  await loadPresets();
  await loadHistory();

  /* Deep link used by the report screenshots and by a demo: 
   *   /?preset=2&autorun=1  fills preset 2 and runs it immediately. */
  const params = new URLSearchParams(window.location.search);
  const presetParam = params.get("preset");
  if (presetParam !== null) {
    const presets = await fetch("/api/presets").then((response) => response.json());
    const preset = presets.presets[Number(presetParam)] || presets.presets[0];
    if (preset) {
      fillForm(preset);
      updateHint();
      if (params.get("autorun") === "1") {
        await run();
      }
    }
  }
});
