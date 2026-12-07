(() => {
  "use strict";

  const KNOWN_DEMO_PINS = {
    "4532019283741101": "1234",
    "5412751234562202": "4321",
    "4916880011223303": "2580"
  };

  const state = {
    activeView: "atm", // atm | holder | admin
    screen: "welcome",
    soundEnabled: true,
    sessionToken: null,
    insertedCardNumber: "",
    account: null,
    cassette: null,
    demoCards: [],
    adminAccounts: [],
    adminProfile: null,
    lastReceipt: null,
    lastDispensed: null,
    resultSummary: null,
    transactions: [],
    pinBuffer: "",
    cardInputBuffer: "",
    withdrawBuffer: "",
    depositBills: { 100: 0, 50: 0, 20: 0, 10: 0 },
    transferTarget: "",
    transferAmount: "",
    transferNote: "",
    pinOld: "",
    pinNew: "",
    pinConfirm: "",
    message: null,
    adminPin: null,
    softKeyHandlers: {}
  };

  /* ---------------- Audio & Humanoid Concierge ---------------- */

  let audioCtx = null;
  function beep(freq = 880, duration = 0.055, type = "sine") {
    if (!state.soundEnabled) return;
    try {
      const AC = window.AudioContext || window.webkitAudioContext;
      if (!AC) return;
      if (!audioCtx) audioCtx = new AC();
      const osc = audioCtx.createOscillator();
      const gain = audioCtx.createGain();
      osc.type = type;
      osc.frequency.value = freq;
      gain.gain.setValueAtTime(0.06, audioCtx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.001, audioCtx.currentTime + duration);
      osc.connect(gain);
      gain.connect(audioCtx.destination);
      osc.start();
      osc.stop(audioCtx.currentTime + duration);
    } catch (_) {
      // Ignore browser autoplay restrictions
    }
  }

  function playSuccessChime() {
    beep(660, 0.07);
    setTimeout(() => beep(880, 0.09), 80);
    setTimeout(() => beep(1174, 0.14), 160);
  }

  function playErrorTone() {
    beep(240, 0.14, "sawtooth");
    setTimeout(() => beep(190, 0.18, "sawtooth"), 150);
  }

  function setConcierge(mood, badgeText, speechText) {
    const card = document.getElementById("conciergeCard");
    const badge = document.getElementById("conciergeMood");
    const speech = document.getElementById("conciergeSpeech");
    const mouth = document.getElementById("humanoidMouth");
    if (!card || !badge || !speech) return;

    card.classList.remove("happy", "alert");
    if (mood === "happy") {
      card.classList.add("happy");
      if (mouth) mouth.setAttribute("d", "M41 43 Q48 51 55 43");
    } else if (mood === "alert") {
      card.classList.add("alert");
      if (mouth) mouth.setAttribute("d", "M42 47 Q48 43 54 47");
    } else {
      if (mouth) mouth.setAttribute("d", "M42 44 Q48 49 54 44");
    }
    badge.textContent = badgeText;
    speech.textContent = speechText;
  }

  function initialsOf(name) {
    const parts = String(name || "U").trim().split(/\s+/);
    if (parts.length >= 2) return (parts[0][0] + parts[parts.length - 1][0]).toUpperCase();
    return parts[0].slice(0, 2).toUpperCase();
  }

  function fmtMoney(cents) {
    const val = (Number(cents || 0) / 100).toLocaleString("en-US", {
      minimumFractionDigits: 2,
      maximumFractionDigits: 2
    });
    return `$${val}`;
  }

  function escHtml(str) {
    return String(str ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  async function api(path, options = {}) {
    const headers = { "Content-Type": "application/json", ...(options.headers || {}) };
    if (state.sessionToken) {
      headers["Authorization"] = `Bearer ${state.sessionToken}`;
    }
    const res = await fetch(path, { ...options, headers });
    const data = await res.json().catch(() => ({ ok: false, error: "Invalid server response" }));
    if (!res.ok || !data.ok) {
      const err = new Error(data.error || `HTTP ${res.status}`);
      err.code = data.code;
      throw err;
    }
    return data;
  }

  /* ---------------- Top Navigation Views ---------------- */

  function switchView(view) {
    state.activeView = view;
    document.querySelectorAll(".mode-tab").forEach((b) => {
      b.classList.toggle("active", b.dataset.view === view);
    });
    document.getElementById("viewAtm").classList.toggle("hidden", view !== "atm");
    document.getElementById("viewHolder").classList.toggle("hidden", view !== "holder");
    document.getElementById("viewAdmin").classList.toggle("hidden", view !== "admin");

    if (view === "atm") {
      setConcierge("normal", "ATM KIOSK", "Welcome to our self-service ATM terminal. Insert your card or pick one from your wallet.");
      renderScreen();
    } else if (view === "holder") {
      renderHolderPortal();
      if (state.sessionToken && state.account) {
        setConcierge("happy", "PERSONAL BANKING", `Welcome back, ${state.account.holder_name}! All your account details and money services are ready.`);
      } else {
        setConcierge("normal", "HOLDER SIGN-IN", "Please sign in with your Account Number or Card Number and 4-digit PIN to access your account.");
      }
    } else if (view === "admin") {
      if (state.adminPin) {
        loadAdminOverview().catch(() => {});
        setConcierge("normal", "ADMIN PORTAL", "Branch Administration is unlocked. You can open accounts, edit holder KYC details, or update admin profile.");
      } else {
        setConcierge("normal", "ADMIN SECURITY", "Please verify your Branch Administrator PIN (default: 999999) to manage accounts and ATM cassettes.");
      }
    }
  }

  document.querySelectorAll(".mode-tab").forEach((btn) => {
    btn.addEventListener("click", () => {
      beep(860, 0.045);
      switchView(btn.dataset.view);
    });
  });

  /* ---------------- Data Refresh ---------------- */

  async function refreshHealthAndWallet() {
    const pill = document.getElementById("serverStatusPill");
    const txt = document.getElementById("serverStatusText");
    try {
      const [health, cardsData] = await Promise.all([
        api("/api/health"),
        api("/api/demo-cards")
      ]);
      pill.classList.add("online");
      txt.textContent = "ATM ONLINE • SQLITE CONNECTED";
      state.cassette = health.cassette;
      state.demoCards = cardsData.cards || [];
      renderCassetteMonitor();
      renderWallet();
      renderHolderQuickFill();
    } catch (_) {
      pill.classList.remove("online");
      txt.textContent = "OFFLINE";
    }
  }

  /* ---------------- Shared Receipt & Hardware Visuals ---------------- */

  function buildReceiptHtml(r, acc) {
    if (!r) {
      return `<div class="receipt-empty">Complete a transaction to generate a thermal receipt.</div>`;
    }
    const denomEntries = r.denominations
      ? Object.entries(r.denominations).filter(([, cnt]) => Number(cnt) > 0)
      : [];
    const denomText = denomEntries.length
      ? denomEntries.map(([d, c]) => `$${d}×${c}`).join(" ")
      : "N/A";

    return `
      <div class="receipt-center">APEX NATIONAL BANK</div>
      <div class="receipt-center">ATM TERMINAL #ANB-0402</div>
      <div class="receipt-divider"></div>
      <div class="receipt-line"><span>DATE/TIME:</span><span>${escHtml(r.created_at)}</span></div>
      <div class="receipt-line"><span>TX REF:</span><span>${escHtml(r.tx_ref)}</span></div>
      <div class="receipt-line"><span>HOLDER:</span><span>${escHtml(acc ? acc.holder_name : "")}</span></div>
      <div class="receipt-line"><span>CARD:</span><span>${escHtml(acc ? acc.masked_card : "****")}</span></div>
      <div class="receipt-line"><span>TYPE:</span><span>${escHtml(r.tx_type)}</span></div>
      ${r.counterparty_account ? `<div class="receipt-line"><span>TO ACC:</span><span>${escHtml(r.counterparty_account)}</span></div>` : ""}
      <div class="receipt-divider"></div>
      <div class="receipt-line"><span>AMOUNT:</span><strong>${fmtMoney(r.amount_cents)}</strong></div>
      ${denomEntries.length ? `<div class="receipt-line"><span>BILLS:</span><span>${escHtml(denomText)}</span></div>` : ""}
      <div class="receipt-line"><span>AVAIL BAL:</span><strong>${fmtMoney(r.balance_after_cents)}</strong></div>
      <div class="receipt-divider"></div>
      <div class="receipt-center">THANK YOU FOR BANKING WITH US</div>
    `;
  }

  function renderReceiptPaper() {
    const html = buildReceiptHtml(state.lastReceipt, state.account);
    const atmPaper = document.getElementById("receiptPaper");
    const atmBtn = document.getElementById("printReceiptBtn");
    const holderPaper = document.getElementById("holderReceiptPaper");
    const holderBtn = document.getElementById("hDownloadReceiptBtn");

    if (atmPaper) atmPaper.innerHTML = html;
    if (atmBtn) atmBtn.disabled = !state.lastReceipt;
    if (holderPaper) holderPaper.innerHTML = html;
    if (holderBtn) holderBtn.disabled = !state.lastReceipt;
  }

  function downloadLastReceipt() {
    if (!state.lastReceipt) return;
    const text = document.getElementById("receiptPaper").innerText;
    const blob = new Blob([text + "\n"], { type: "text/plain" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = `${state.lastReceipt.tx_ref}.txt`;
    a.click();
    URL.revokeObjectURL(url);
  }

  function updateHardwareSlots() {
    const cardLed = document.getElementById("cardSlotLed");
    const cardVis = document.getElementById("insertedCardVisual");
    const cardLbl = document.getElementById("insertedCardLabel");
    const receiptLed = document.getElementById("receiptSlotLed");
    const receiptStatus = document.getElementById("receiptSlotStatus");

    if (state.insertedCardNumber) {
      cardLed.className = "slot-led green";
      cardVis.classList.add("active");
      const last4 = state.insertedCardNumber.slice(-4);
      cardLbl.textContent = state.account
        ? `${state.account.holder_name.split(" ")[0].toUpperCase()} ••${last4}`
        : `CARD •••• ${last4}`;
    } else {
      cardLed.className = "slot-led";
      cardVis.classList.remove("active");
      cardLbl.textContent = "NO CARD";
    }

    if (state.lastReceipt) {
      receiptLed.className = "slot-led green";
      receiptStatus.textContent = `PRINTED ${state.lastReceipt.tx_ref}`;
    } else {
      receiptLed.className = "slot-led";
      receiptStatus.textContent = "PAPER READY";
    }
  }

  function showDispensedCash(dispensed) {
    const tray = document.getElementById("cashDispenserTray");
    const led = document.getElementById("cashSlotLed");
    if (!dispensed) {
      led.className = "slot-led";
      tray.innerHTML = `<span class="tray-idle">DISPENSER READY</span>`;
      return;
    }

    const pills = [];
    for (const denom of ["100", "50", "20", "10"]) {
      const cnt = Number(dispensed[denom] || 0);
      if (cnt > 0) {
        pills.push(`<span class="banknote-pill">$${denom} × ${cnt}</span>`);
      }
    }
    if (!pills.length) {
      led.className = "slot-led";
      tray.innerHTML = `<span class="tray-idle">DISPENSER READY</span>`;
      return;
    }
    led.className = "slot-led green";
    tray.innerHTML = pills.join("");
  }

  function renderCassetteGridInto(targetId) {
    if (!state.cassette) return;
    const grid = document.getElementById(targetId);
    if (!grid) return;
    const caps = { 100: 100, 50: 120, 20: 200, 10: 200 };
    const bills = state.cassette.bills || {};
    grid.innerHTML = ["100", "50", "20", "10"]
      .map((d) => {
        const count = Number(bills[d] || 0);
        const pct = Math.min(100, Math.round((count / caps[d]) * 100));
        return `
          <div class="cassette-item">
            <div class="cassette-top">
              <span>$${d} Bills</span>
              <span>${count} pcs</span>
            </div>
            <div class="cassette-bar"><div style="width:${pct}%"></div></div>
          </div>
        `;
      })
      .join("");
  }

  function renderCassetteMonitor() {
    if (!state.cassette) return;
    document.getElementById("cassetteTotalBadge").textContent = fmtMoney(state.cassette.total_cents);
    const admTotal = document.getElementById("adminCassetteTotal");
    if (admTotal) admTotal.textContent = fmtMoney(state.cassette.total_cents);
    renderCassetteGridInto("cassetteGrid");
    renderCassetteGridInto("adminCassetteGrid");
  }

  function renderWallet() {
    const list = document.getElementById("walletList");
    if (!state.demoCards.length) {
      list.innerHTML = `<div class="panel-hint">No cards found.</div>`;
      return;
    }
    list.innerHTML = state.demoCards
      .map((c) => {
        const knownPin = KNOWN_DEMO_PINS[c.card_number];
        const isCurrent = state.insertedCardNumber === c.card_number;
        return `
          <div class="wallet-card ${c.is_locked ? "locked" : ""}">
            <div class="wallet-card-info">
              <h3>${escHtml(c.holder_name)} <span class="muted">(${escHtml(c.account_type)})</span></h3>
              <div class="wallet-card-meta">${escHtml(c.card_number)} &bull; Acc ${escHtml(c.account_number)}</div>
              <div class="wallet-card-meta">Balance: <strong>${fmtMoney(c.balance_cents)}</strong> ${c.is_locked ? "• 🔒 LOCKED" : ""}</div>
              ${knownPin ? `<div class="wallet-card-pin">PIN: <strong>${knownPin}</strong></div>` : ""}
            </div>
            <button class="btn-small insert-card-btn" data-card="${escHtml(c.card_number)}" type="button">
              ${isCurrent ? "Inserted" : "Insert Card"}
            </button>
          </div>
        `;
      })
      .join("");

    list.querySelectorAll(".insert-card-btn").forEach((btn) => {
      btn.addEventListener("click", () => insertCard(btn.dataset.card));
    });
  }

  function renderHolderQuickFill() {
    const box = document.getElementById("holderQuickFillChips");
    if (!box) return;
    box.innerHTML = state.demoCards
      .map((c) => {
        const pin = KNOWN_DEMO_PINS[c.card_number] || "";
        return `
          <button class="btn-small quick-holder-btn" data-acc="${escHtml(c.account_number)}" data-pin="${escHtml(pin)}" type="button">
            ${escHtml(c.holder_name)} (${escHtml(c.account_number)})
          </button>
        `;
      })
      .join("");
    box.querySelectorAll(".quick-holder-btn").forEach((b) => {
      b.addEventListener("click", () => {
        document.getElementById("holderLoginId").value = b.dataset.acc;
        document.getElementById("holderLoginPin").value = b.dataset.pin;
      });
    });
  }

  /* ---------------- ATM Kiosk Actions ---------------- */

  function setScreen(screen, message = null) {
    state.screen = screen;
    state.message = message;
    renderScreen();
  }

  async function insertCard(cardNumber) {
    const clean = String(cardNumber || "").replace(/\s+/g, "");
    if (!clean) return;
    beep(920, 0.06);
    showDispensedCash(null);
    state.sessionToken = null;
    state.account = null;
    state.pinBuffer = "";
    state.insertedCardNumber = clean;

    try {
      const data = await api("/api/atm/insert-card", {
        method: "POST",
        body: JSON.stringify({ card_number: clean })
      });
      state.account = data.account;
      setConcierge("normal", "VERIFYING PIN", `Welcome, ${data.account.holder_name}! Please enter your 4-digit security PIN on the keypad.`);
      setScreen("pin");
      updateHardwareSlots();
      renderWallet();
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "CARD NOTICE", err.message);
      if (err.code === -5) {
        setScreen("welcome", {
          type: "error",
          text: "Card is LOCKED after 3 failed PIN attempts. Unlock it from the Admin Portal."
        });
      } else {
        state.insertedCardNumber = "";
        setScreen("welcome", { type: "error", text: err.message });
      }
      updateHardwareSlots();
      renderWallet();
    }
  }

  async function submitPin() {
    if (state.pinBuffer.length !== 4) {
      playErrorTone();
      state.message = { type: "error", text: "Please enter a 4-digit PIN." };
      renderScreen();
      return;
    }
    try {
      const data = await api("/api/atm/verify-pin", {
        method: "POST",
        body: JSON.stringify({
          card_number: state.insertedCardNumber,
          pin: state.pinBuffer
        })
      });
      state.sessionToken = data.session_token;
      state.account = data.account;
      state.pinBuffer = "";
      playSuccessChime();
      setConcierge("happy", "VERIFIED", `Great to see you, ${data.account.holder_name}! Choose any banking option on the ATM screen.`);
      setScreen("menu");
      updateHardwareSlots();
    } catch (err) {
      state.pinBuffer = "";
      playErrorTone();
      setConcierge("alert", "PIN ERROR", err.message);
      await refreshHealthAndWallet();
      if (err.code === -5) {
        setScreen("welcome", {
          type: "error",
          text: "Card retained/locked due to 3 incorrect PINs. Unlock in Admin Portal."
        });
        state.insertedCardNumber = "";
        updateHardwareSlots();
      } else {
        state.message = { type: "error", text: err.message };
        renderScreen();
      }
    }
  }

  async function ejectCard() {
    beep(600, 0.08);
    if (state.sessionToken) {
      await api("/api/atm/eject-card", { method: "POST" }).catch(() => {});
    }
    state.sessionToken = null;
    state.insertedCardNumber = "";
    state.account = null;
    state.pinBuffer = "";
    state.cardInputBuffer = "";
    state.withdrawBuffer = "";
    showDispensedCash(null);
    updateHardwareSlots();
    renderWallet();
    renderHolderPortal();
    setConcierge("normal", "SIGNED OUT", "Your card has been returned safely. Have a wonderful day!");
    setScreen("welcome", { type: "success", text: "Card ejected safely. Please take your card." });
  }

  async function doWithdraw(amountDollars, isFastCash = false) {
    const amt = Number(amountDollars);
    if (!Number.isFinite(amt) || amt <= 0) {
      playErrorTone();
      state.message = { type: "error", text: "Enter a valid withdrawal amount in multiples of $10." };
      renderScreen();
      return;
    }
    try {
      const data = await api("/api/atm/withdraw", {
        method: "POST",
        body: JSON.stringify({ amount_cents: Math.round(amt * 100), fast_cash: isFastCash })
      });
      state.account = data.account;
      state.cassette = data.cassette;
      state.lastReceipt = data.receipt;
      state.lastDispensed = data.dispensed;
      state.withdrawBuffer = "";
      state.resultSummary = {
        title: "Please Take Your Cash",
        amount: data.receipt.amount_cents,
        dispensed: data.dispensed,
        txRef: data.receipt.tx_ref,
        balance: data.account.balance_cents
      };
      playSuccessChime();
      setConcierge("happy", "CASH DISPENSED", `Dispensed ${fmtMoney(data.receipt.amount_cents)} for ${data.account.holder_name}. Please collect your cash and receipt.`);
      showDispensedCash(data.dispensed);
      renderCassetteMonitor();
      renderReceiptPaper();
      updateHardwareSlots();
      await refreshHealthAndWallet();
      setScreen("result");
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "WITHDRAWAL DECLINED", err.message);
      state.message = { type: "error", text: err.message };
      renderScreen();
    }
  }

  async function doDeposit() {
    const b = state.depositBills;
    const total = b[100] * 100 + b[50] * 50 + b[20] * 20 + b[10] * 10;
    if (total <= 0) {
      playErrorTone();
      state.message = { type: "error", text: "Insert at least one bill to deposit." };
      renderScreen();
      return;
    }
    try {
      const data = await api("/api/atm/deposit", {
        method: "POST",
        body: JSON.stringify({
          bill_100: b[100],
          bill_50: b[50],
          bill_20: b[20],
          bill_10: b[10]
        })
      });
      state.account = data.account;
      state.cassette = data.cassette;
      state.lastReceipt = data.receipt;
      state.depositBills = { 100: 0, 50: 0, 20: 0, 10: 0 };
      state.resultSummary = {
        title: "Cash Deposit Credited",
        amount: data.receipt.amount_cents,
        txRef: data.receipt.tx_ref,
        balance: data.account.balance_cents
      };
      playSuccessChime();
      setConcierge("happy", "DEPOSIT CREDITED", `Thank you! ${fmtMoney(data.receipt.amount_cents)} has been credited to your account.`);
      renderCassetteMonitor();
      renderReceiptPaper();
      updateHardwareSlots();
      await refreshHealthAndWallet();
      setScreen("result");
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "DEPOSIT ERROR", err.message);
      state.message = { type: "error", text: err.message };
      renderScreen();
    }
  }

  async function openBalanceScreen() {
    try {
      const data = await api("/api/atm/balance-inquiry", { method: "POST" });
      state.account = data.account;
      state.lastReceipt = data.receipt;
      beep(880, 0.06);
      setConcierge("happy", "BALANCE READY", `Your current available balance is ${fmtMoney(data.account.balance_cents)}.`);
      renderReceiptPaper();
      updateHardwareSlots();
      setScreen("balance");
    } catch (err) {
      playErrorTone();
      setScreen("menu", { type: "error", text: err.message });
    }
  }

  async function openStatementScreen() {
    try {
      const data = await api("/api/atm/transactions?limit=12");
      state.transactions = data.transactions || [];
      beep(880, 0.06);
      setConcierge("normal", "MINI STATEMENT", `Showing your latest ${state.transactions.length} SQLite ledger transactions.`);
      setScreen("statement");
    } catch (err) {
      playErrorTone();
      setScreen("menu", { type: "error", text: err.message });
    }
  }

  async function doTransfer() {
    const target = state.transferTarget.trim();
    const amt = Number(state.transferAmount);
    if (!target || !Number.isFinite(amt) || amt <= 0) {
      playErrorTone();
      state.message = { type: "error", text: "Enter recipient account number and a positive amount." };
      renderScreen();
      return;
    }
    try {
      const data = await api("/api/atm/transfer", {
        method: "POST",
        body: JSON.stringify({
          target_account: target,
          amount_cents: Math.round(amt * 100),
          note: state.transferNote.trim() || "ATM Fund Transfer"
        })
      });
      state.account = data.account;
      state.lastReceipt = data.receipt;
      state.transferTarget = "";
      state.transferAmount = "";
      state.transferNote = "";
      state.resultSummary = {
        title: "Fund Transfer Completed",
        amount: data.receipt.amount_cents,
        txRef: data.receipt.tx_ref,
        balance: data.account.balance_cents
      };
      playSuccessChime();
      setConcierge("happy", "TRANSFER SENT", `Transferred ${fmtMoney(data.receipt.amount_cents)} to account ${target} successfully.`);
      renderReceiptPaper();
      updateHardwareSlots();
      await refreshHealthAndWallet();
      setScreen("result");
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "TRANSFER FAILED", err.message);
      state.message = { type: "error", text: err.message };
      renderScreen();
    }
  }

  async function doChangePin() {
    if (state.pinNew !== state.pinConfirm) {
      playErrorTone();
      state.message = { type: "error", text: "New PIN and confirmation do not match." };
      renderScreen();
      return;
    }
    try {
      const data = await api("/api/atm/change-pin", {
        method: "POST",
        body: JSON.stringify({ old_pin: state.pinOld, new_pin: state.pinNew })
      });
      state.lastReceipt = data.receipt;
      KNOWN_DEMO_PINS[state.account.card_number] = state.pinNew;
      state.pinOld = "";
      state.pinNew = "";
      state.pinConfirm = "";
      state.resultSummary = {
        title: "ATM PIN Updated Successfully",
        amount: 0,
        txRef: data.receipt.tx_ref,
        balance: state.account.balance_cents
      };
      playSuccessChime();
      setConcierge("happy", "PIN UPDATED", "Your 4-digit security PIN has been updated in SQLite.");
      renderReceiptPaper();
      updateHardwareSlots();
      renderWallet();
      setScreen("result");
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "PIN CHANGE FAILED", err.message);
      state.message = { type: "error", text: err.message };
      renderScreen();
    }
  }

  /* ---------------- ATM CRT Screen Renderer ---------------- */

  function bindSoftKeys(map) {
    state.softKeyHandlers = map;
    document.querySelectorAll(".softkey").forEach((btn) => {
      const key = btn.dataset.key;
      const fn = map[key];
      btn.disabled = !fn;
      btn.classList.toggle("active-key", Boolean(fn));
    });
  }

  function renderMsgBanner() {
    if (!state.message) return "";
    return `<div class="crt-msg ${state.message.type}">${escHtml(state.message.text)}</div>`;
  }

  function renderScreen() {
    const body = document.getElementById("crtBody");
    const hdrLeft = document.getElementById("screenHeaderLeft");
    const footer = document.getElementById("crtFooter");
    showDispensedCash(state.screen === "result" ? state.lastDispensed : null);

    if (state.screen === "welcome") {
      hdrLeft.textContent = "WELCOME • INSERT CARD";
      footer.textContent = "SELECT A DEMO CARD ON THE RIGHT OR ENTER CARD NUMBER";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Welcome to Apex National Bank</h2>
          <p>24-Hour Humanoid Self-Service ATM Terminal</p>
        </div>
        <div class="screen-center-card">
          <label style="font-size:0.82rem;color:#93c5fd;display:block;margin-bottom:6px;">
            Enter 16-Digit ATM Card Number:
          </label>
          <input class="crt-input" id="welcomeCardInput" maxlength="16"
                 placeholder="e.g. 4532019283741101" value="${escHtml(state.cardInputBuffer)}" />
          <div style="display:flex;justify-content:space-between;align-items:center;margin-top:12px;">
            <span style="font-size:0.76rem;color:#94a3b8;">Press ENTER or click Insert Card</span>
            <button class="btn-accent" id="welcomeInsertBtn" type="button">Insert Card ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      const inp = document.getElementById("welcomeCardInput");
      inp.addEventListener("input", (e) => {
        state.cardInputBuffer = e.target.value.replace(/\D/g, "");
        e.target.value = state.cardInputBuffer;
      });
      document.getElementById("welcomeInsertBtn").addEventListener("click", () => {
        insertCard(state.cardInputBuffer);
      });
      bindSoftKeys({ R4: () => insertCard(state.cardInputBuffer) });
      return;
    }

    if (state.screen === "pin") {
      hdrLeft.textContent = `CARD: ${state.account ? state.account.masked_card : ""}`;
      footer.textContent = "USE PIN PAD OR KEYBOARD • PRESS ENTER TO VERIFY";
      const dots = "•".repeat(state.pinBuffer.length).padEnd(4, "_").split("").join(" ");
      body.innerHTML = `
        <div class="screen-title">
          <h2>Hello, ${escHtml(state.account ? state.account.holder_name : "Customer")}</h2>
          <p>Please enter your 4-digit Personal Identification Number (PIN)</p>
        </div>
        <div class="screen-center-card">
          <div class="pin-dots">${dots}</div>
          <div style="display:flex;justify-content:space-between;gap:10px;margin-top:10px;">
            <button class="btn-ghost" id="pinCancelBtn" type="button">◂ Return Card</button>
            <button class="btn-accent" id="pinSubmitBtn" type="button">Verify PIN ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      document.getElementById("pinCancelBtn").addEventListener("click", ejectCard);
      document.getElementById("pinSubmitBtn").addEventListener("click", submitPin);
      bindSoftKeys({ L4: ejectCard, R4: submitPin });
      return;
    }

    if (state.screen === "menu") {
      hdrLeft.textContent = `${state.account.holder_name.toUpperCase()} • ${state.account.account_type.toUpperCase()}`;
      footer.textContent = `AVAIL BAL: ${fmtMoney(state.account.balance_cents)} • PRESS BEZEL KEY OR CLICK OPTION`;
      body.innerHTML = `
        <div class="screen-title">
          <h2>Select a Transaction</h2>
          <p>Account #${escHtml(state.account.account_number)} &bull; Daily Limit Left: ${fmtMoney(state.account.daily_remaining_cents)}</p>
        </div>
        <div class="menu-grid">
          <div class="menu-col">
            <button class="menu-btn" data-act="fast"><span>◂ Fast Cash</span><span>$20–$500</span></button>
            <button class="menu-btn" data-act="withdraw"><span>◂ Cash Withdrawal</span><span>Custom</span></button>
            <button class="menu-btn" data-act="deposit"><span>◂ Cash Deposit</span><span>Bills</span></button>
            <button class="menu-btn" data-act="balance"><span>◂ Balance Inquiry</span><span>Live</span></button>
          </div>
          <div class="menu-col">
            <button class="menu-btn" data-act="statement"><span>Recent Txns</span><span>Mini Statement ▸</span></button>
            <button class="menu-btn" data-act="transfer"><span>Send Funds</span><span>Fund Transfer ▸</span></button>
            <button class="menu-btn" data-act="pin"><span>Security</span><span>Change PIN ▸</span></button>
            <button class="menu-btn danger" data-act="eject"><span>Exit</span><span>Return Card ▸</span></button>
          </div>
        </div>
        ${renderMsgBanner()}
      `;
      const actions = {
        fast: () => { beep(); setScreen("fast_cash"); },
        withdraw: () => { beep(); state.withdrawBuffer = ""; setScreen("withdraw"); },
        deposit: () => { beep(); state.depositBills = { 100: 0, 50: 0, 20: 0, 10: 0 }; setScreen("deposit"); },
        balance: openBalanceScreen,
        statement: openStatementScreen,
        transfer: () => { beep(); setScreen("transfer"); },
        pin: () => { beep(); state.pinOld = ""; state.pinNew = ""; state.pinConfirm = ""; setScreen("change_pin"); },
        eject: ejectCard
      };
      body.querySelectorAll(".menu-btn").forEach((b) => {
        b.addEventListener("click", () => actions[b.dataset.act]());
      });
      bindSoftKeys({
        L1: actions.fast, L2: actions.withdraw, L3: actions.deposit, L4: actions.balance,
        R1: actions.statement, R2: actions.transfer, R3: actions.pin, R4: actions.eject
      });
      return;
    }

    if (state.screen === "fast_cash") {
      hdrLeft.textContent = "FAST CASH WITHDRAWAL";
      footer.textContent = "SELECT PRESET AMOUNT (MULTIPLES OF $10)";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Fast Cash</h2>
          <p>Select an instant cash amount • Balance: ${fmtMoney(state.account.balance_cents)}</p>
        </div>
        <div class="menu-grid">
          <div class="menu-col">
            <button class="menu-btn" data-amt="20"><span>◂ $20</span></button>
            <button class="menu-btn" data-amt="40"><span>◂ $40</span></button>
            <button class="menu-btn" data-amt="60"><span>◂ $60</span></button>
            <button class="menu-btn" data-amt="100"><span>◂ $100</span></button>
          </div>
          <div class="menu-col">
            <button class="menu-btn" data-amt="200"><span>$200 ▸</span></button>
            <button class="menu-btn" data-amt="300"><span>$300 ▸</span></button>
            <button class="menu-btn" data-amt="500"><span>$500 ▸</span></button>
            <button class="menu-btn danger" id="fastBackBtn"><span>Main Menu ▸</span></button>
          </div>
        </div>
        ${renderMsgBanner()}
      `;
      body.querySelectorAll("[data-amt]").forEach((b) => {
        b.addEventListener("click", () => doWithdraw(Number(b.dataset.amt), true));
      });
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("fastBackBtn").addEventListener("click", back);
      bindSoftKeys({
        L1: () => doWithdraw(20, true), L2: () => doWithdraw(40, true),
        L3: () => doWithdraw(60, true), L4: () => doWithdraw(100, true),
        R1: () => doWithdraw(200, true), R2: () => doWithdraw(300, true),
        R3: () => doWithdraw(500, true), R4: back
      });
      return;
    }

    if (state.screen === "withdraw") {
      hdrLeft.textContent = "CASH WITHDRAWAL";
      footer.textContent = "AVAILABLE DENOMINATIONS: $100, $50, $20, $10";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Cash Withdrawal</h2>
          <p>Balance: ${fmtMoney(state.account.balance_cents)} &bull; Daily Limit Left: ${fmtMoney(state.account.daily_remaining_cents)}</p>
        </div>
        <div class="screen-center-card">
          <label style="font-size:0.82rem;color:#93c5fd;display:block;margin-bottom:6px;">
            Enter Amount in USD (multiples of $10):
          </label>
          <input class="crt-input" id="withdrawInput" placeholder="e.g. 130" value="${escHtml(state.withdrawBuffer)}" />
          <div style="display:flex;justify-content:space-between;margin-top:12px;">
            <button class="btn-ghost" id="wdBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="wdConfirmBtn" type="button">Dispense Cash ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      const inp = document.getElementById("withdrawInput");
      inp.addEventListener("input", (e) => {
        state.withdrawBuffer = e.target.value.replace(/\D/g, "");
        e.target.value = state.withdrawBuffer;
      });
      const back = () => { beep(); setScreen("menu"); };
      const confirm = () => doWithdraw(state.withdrawBuffer, false);
      document.getElementById("wdBackBtn").addEventListener("click", back);
      document.getElementById("wdConfirmBtn").addEventListener("click", confirm);
      bindSoftKeys({ L4: back, R4: confirm });
      return;
    }

    if (state.screen === "deposit") {
      hdrLeft.textContent = "CASH DEPOSIT ACCEPTOR";
      const b = state.depositBills;
      const total = (b[100] * 100 + b[50] * 50 + b[20] * 20 + b[10] * 10) * 100;
      footer.textContent = `TOTAL INSERTED INTO ACCEPTOR: ${fmtMoney(total)}`;
      body.innerHTML = `
        <div class="screen-title">
          <h2>Deposit Cash Bills</h2>
          <p>Specify bills fed into the ATM cash acceptor slot</p>
        </div>
        <div class="screen-center-card">
          <div class="bill-counter-grid">
            ${[100, 50, 20, 10].map((d) => `
              <div class="bill-counter-item">
                <span>$${d} Bills</span>
                <div class="bill-counter-controls">
                  <button class="bill-step-btn" data-d="${d}" data-op="-" type="button">−</button>
                  <span>${b[d]}</span>
                  <button class="bill-step-btn" data-d="${d}" data-op="+" type="button">+</button>
                </div>
              </div>
            `).join("")}
          </div>
          <div class="stat-row">
            <span>Deposit Total</span>
            <span class="stat-val big">${fmtMoney(total)}</span>
          </div>
          <div style="display:flex;justify-content:space-between;margin-top:10px;">
            <button class="btn-ghost" id="depBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="depConfirmBtn" type="button">Confirm Deposit ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      body.querySelectorAll(".bill-step-btn").forEach((btn) => {
        btn.addEventListener("click", () => {
          beep(780, 0.04);
          const d = Number(btn.dataset.d);
          if (btn.dataset.op === "+") state.depositBills[d]++;
          else if (state.depositBills[d] > 0) state.depositBills[d]--;
          renderScreen();
        });
      });
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("depBackBtn").addEventListener("click", back);
      document.getElementById("depConfirmBtn").addEventListener("click", doDeposit);
      bindSoftKeys({ L4: back, R4: doDeposit });
      return;
    }

    if (state.screen === "balance") {
      hdrLeft.textContent = "BALANCE INQUIRY";
      footer.textContent = "BALANCE INQUIRY LOGGED TO SQLITE";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Account Balance Summary</h2>
          <p>${escHtml(state.account.holder_name)} &bull; ${escHtml(state.account.account_type)}</p>
        </div>
        <div class="screen-center-card">
          <div class="stat-row"><span>Account Number</span><span class="stat-val">${escHtml(state.account.account_number)}</span></div>
          <div class="stat-row"><span>Card Number</span><span class="stat-val">${escHtml(state.account.masked_card)}</span></div>
          <div class="stat-row"><span>Available Balance</span><span class="stat-val big">${fmtMoney(state.account.balance_cents)}</span></div>
          <div class="stat-row"><span>Daily Limit</span><span class="stat-val">${fmtMoney(state.account.daily_limit_cents)}</span></div>
          <div class="stat-row"><span>Daily Limit Remaining</span><span class="stat-val">${fmtMoney(state.account.daily_remaining_cents)}</span></div>
          <div style="display:flex;justify-content:space-between;margin-top:12px;">
            <button class="btn-ghost" id="balBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="balEjectBtn" type="button">Return Card ▸</button>
          </div>
        </div>
      `;
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("balBackBtn").addEventListener("click", back);
      document.getElementById("balEjectBtn").addEventListener("click", ejectCard);
      bindSoftKeys({ L4: back, R4: ejectCard });
      return;
    }

    if (state.screen === "statement") {
      hdrLeft.textContent = "MINI STATEMENT";
      footer.textContent = "LATEST TRANSACTIONS FROM SQLITE LEDGER";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Mini Statement</h2>
          <p>Account #${escHtml(state.account.account_number)}</p>
        </div>
        <div class="screen-center-card" style="padding:10px;">
          <div class="mini-scroll">
            <table class="mini-table">
              <thead>
                <tr><th>Date/Time</th><th>Type</th><th>Amount</th><th>Balance</th></tr>
              </thead>
              <tbody>
                ${state.transactions.length ? state.transactions.map((t) => `
                  <tr>
                    <td>${escHtml(t.created_at.slice(5, 16))}</td>
                    <td>${escHtml(t.tx_type)}</td>
                    <td>${fmtMoney(t.amount_cents)}</td>
                    <td>${fmtMoney(t.balance_after_cents)}</td>
                  </tr>
                `).join("") : `<tr><td colspan="4">No transactions recorded.</td></tr>`}
              </tbody>
            </table>
          </div>
          <div style="display:flex;justify-content:space-between;">
            <button class="btn-ghost" id="stBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="stEjectBtn" type="button">Return Card ▸</button>
          </div>
        </div>
      `;
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("stBackBtn").addEventListener("click", back);
      document.getElementById("stEjectBtn").addEventListener("click", ejectCard);
      bindSoftKeys({ L4: back, R4: ejectCard });
      return;
    }

    if (state.screen === "transfer") {
      hdrLeft.textContent = "FUND TRANSFER";
      footer.textContent = "DEMO TARGET ACCOUNTS: 1001001001, 1001002002, 1001003003";
      body.innerHTML = `
        <div class="screen-title">
          <h2>ATM Fund Transfer</h2>
          <p>Available Balance: ${fmtMoney(state.account.balance_cents)}</p>
        </div>
        <div class="screen-center-card" style="display:flex;flex-direction:column;gap:8px;">
          <input class="crt-input" id="trTargetInput" placeholder="Recipient Account # (e.g. 1001002002)" value="${escHtml(state.transferTarget)}" />
          <input class="crt-input" id="trAmtInput" placeholder="Amount in USD (e.g. 150)" value="${escHtml(state.transferAmount)}" />
          <input class="crt-input" id="trNoteInput" placeholder="Note (optional)" value="${escHtml(state.transferNote)}" />
          <div style="display:flex;justify-content:space-between;margin-top:4px;">
            <button class="btn-ghost" id="trBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="trSendBtn" type="button">Transfer Funds ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      document.getElementById("trTargetInput").addEventListener("input", (e) => state.transferTarget = e.target.value);
      document.getElementById("trAmtInput").addEventListener("input", (e) => state.transferAmount = e.target.value);
      document.getElementById("trNoteInput").addEventListener("input", (e) => state.transferNote = e.target.value);
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("trBackBtn").addEventListener("click", back);
      document.getElementById("trSendBtn").addEventListener("click", doTransfer);
      bindSoftKeys({ L4: back, R4: doTransfer });
      return;
    }

    if (state.screen === "change_pin") {
      hdrLeft.textContent = "CHANGE ATM PIN";
      footer.textContent = "PIN MUST BE 4 NUMERIC DIGITS";
      body.innerHTML = `
        <div class="screen-title">
          <h2>Change Card PIN</h2>
          <p>Update your 4-digit security PIN</p>
        </div>
        <div class="screen-center-card" style="display:flex;flex-direction:column;gap:8px;">
          <input class="crt-input" type="password" maxlength="4" id="cpOld" placeholder="Current 4-digit PIN" value="${escHtml(state.pinOld)}" />
          <input class="crt-input" type="password" maxlength="4" id="cpNew" placeholder="New 4-digit PIN" value="${escHtml(state.pinNew)}" />
          <input class="crt-input" type="password" maxlength="4" id="cpConfirm" placeholder="Confirm New PIN" value="${escHtml(state.pinConfirm)}" />
          <div style="display:flex;justify-content:space-between;margin-top:4px;">
            <button class="btn-ghost" id="cpBackBtn" type="button">◂ Main Menu</button>
            <button class="btn-accent" id="cpSaveBtn" type="button">Update PIN ▸</button>
          </div>
          ${renderMsgBanner()}
        </div>
      `;
      document.getElementById("cpOld").addEventListener("input", (e) => state.pinOld = e.target.value);
      document.getElementById("cpNew").addEventListener("input", (e) => state.pinNew = e.target.value);
      document.getElementById("cpConfirm").addEventListener("input", (e) => state.pinConfirm = e.target.value);
      const back = () => { beep(); setScreen("menu"); };
      document.getElementById("cpBackBtn").addEventListener("click", back);
      document.getElementById("cpSaveBtn").addEventListener("click", doChangePin);
      bindSoftKeys({ L4: back, R4: doChangePin });
      return;
    }

    if (state.screen === "result" && state.resultSummary) {
      const s = state.resultSummary;
      hdrLeft.textContent = "TRANSACTION COMPLETE";
      footer.textContent = "THERMAL RECEIPT GENERATED ON RIGHT PANEL";
      const billsLine = s.dispensed
        ? Object.entries(s.dispensed).filter(([, c]) => c > 0).map(([d, c]) => `$${d} × ${c}`).join(", ")
        : "";
      body.innerHTML = `
        <div class="screen-title">
          <h2>✓ ${escHtml(s.title)}</h2>
          <p>Reference: ${escHtml(s.txRef)}</p>
        </div>
        <div class="screen-center-card">
          ${s.amount > 0 ? `<div class="stat-row"><span>Transaction Amount</span><span class="stat-val big">${fmtMoney(s.amount)}</span></div>` : ""}
          ${billsLine ? `<div class="stat-row"><span>Bills Dispensed</span><span class="stat-val">${escHtml(billsLine)}</span></div>` : ""}
          <div class="stat-row"><span>New Available Balance</span><span class="stat-val">${fmtMoney(s.balance)}</span></div>
          <div style="display:flex;justify-content:space-between;margin-top:14px;">
            <button class="btn-ghost" id="resMenuBtn" type="button">◂ Another Transaction</button>
            <button class="btn-accent" id="resEjectBtn" type="button">Return Card ▸</button>
          </div>
        </div>
      `;
      const toMenu = () => { beep(); state.lastDispensed = null; setScreen("menu"); };
      document.getElementById("resMenuBtn").addEventListener("click", toMenu);
      document.getElementById("resEjectBtn").addEventListener("click", ejectCard);
      bindSoftKeys({ L4: toMenu, R4: ejectCard });
    }
  }

  /* ---------------- Account Holder Portal ---------------- */

  function setHolderFeedback(type, msg) {
    const el = document.getElementById("holderActionFeedback");
    if (!el) return;
    if (!msg) {
      el.classList.add("hidden");
      return;
    }
    el.className = `crt-msg ${type}`;
    el.textContent = msg;
    el.classList.remove("hidden");
  }

  async function refreshHolderTransactions() {
    if (!state.sessionToken) return;
    try {
      const data = await api("/api/atm/transactions?limit=15");
      state.transactions = data.transactions || [];
      const tbody = document.querySelector("#holderTxTable tbody");
      if (!tbody) return;
      tbody.innerHTML = state.transactions.length
        ? state.transactions.map((t) => `
          <tr>
            <td><code>${escHtml(t.tx_ref)}</code></td>
            <td>${escHtml(t.created_at)}</td>
            <td>${escHtml(t.tx_type)}</td>
            <td>${fmtMoney(t.amount_cents)}</td>
            <td>${fmtMoney(t.balance_after_cents)}</td>
            <td>${escHtml(t.note)}</td>
          </tr>
        `).join("")
        : `<tr><td colspan="6">No transactions yet.</td></tr>`;
    } catch (_) {}
  }

  function renderHolderPortal() {
    const signInBox = document.getElementById("holderSignInBox");
    const dash = document.getElementById("holderDashboard");
    const signedIn = Boolean(state.sessionToken && state.account);

    signInBox.classList.toggle("hidden", signedIn);
    dash.classList.toggle("hidden", !signedIn);
    if (!signedIn) return;

    const a = state.account;
    document.getElementById("holderAvatarInitials").textContent = initialsOf(a.holder_name);
    document.getElementById("holderHeroName").textContent = a.holder_name;
    document.getElementById("holderHeroMeta").textContent = `${a.account_type} Account • #${a.account_number} • ${a.masked_card}`;
    document.getElementById("holderHeroBalance").textContent = fmtMoney(a.balance_cents);
    document.getElementById("holderHeroLimit").textContent = `Daily Limit Remaining: ${fmtMoney(a.daily_remaining_cents)} of ${fmtMoney(a.daily_limit_cents)}`;
    document.getElementById("holderStatusBadge").textContent = a.is_locked ? "LOCKED" : "ACTIVE";

    const details = [
      ["Full Name", a.holder_name],
      ["Account Number", a.account_number],
      ["Card Number", a.masked_card],
      ["Account Type", a.account_type],
      ["Phone", a.phone || "—"],
      ["Email", a.email || "—"],
      ["Village (Vill)", a.vill || "—"],
      ["District (Dist)", a.dist || "—"],
      ["State", a.state || "—"],
      ["Opened On", a.created_at || "—"]
    ];
    document.getElementById("holderAllDetails").innerHTML = details
      .map(([lbl, val]) => `
        <div class="detail-tile">
          <span class="lbl">${escHtml(lbl)}</span>
          <span class="val">${escHtml(val)}</span>
        </div>
      `)
      .join("");

    renderReceiptPaper();
    refreshHolderTransactions();
  }

  document.getElementById("holderSignInBtn").addEventListener("click", async () => {
    const identifier = document.getElementById("holderLoginId").value.trim();
    const pin = document.getElementById("holderLoginPin").value.trim();
    const errBox = document.getElementById("holderLoginError");
    errBox.classList.add("hidden");

    try {
      const data = await api("/api/auth/signin", {
        method: "POST",
        body: JSON.stringify({ identifier, pin })
      });
      state.sessionToken = data.session_token;
      state.account = data.account;
      state.insertedCardNumber = data.account.card_number;
      document.getElementById("holderLoginPin").value = "";
      playSuccessChime();
      setConcierge("happy", "WELCOME BACK", `Welcome, ${data.account.holder_name}! Your full account profile and banking tools are ready.`);
      updateHardwareSlots();
      renderWallet();
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      errBox.textContent = err.message;
      errBox.classList.remove("hidden");
      setConcierge("alert", "SIGN-IN ISSUE", err.message);
    }
  });

  document.getElementById("holderSignOutBtn").addEventListener("click", async () => {
    await ejectCard();
    renderHolderPortal();
  });

  document.querySelectorAll(".subtab[data-htab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      beep(860, 0.04);
      const tab = btn.dataset.htab;
      document.querySelectorAll(".subtab[data-htab]").forEach((b) => b.classList.toggle("active", b === btn));
      document.querySelectorAll(".htab-panel").forEach((p) => p.classList.toggle("hidden", p.id !== `htab-${tab}`));
      setHolderFeedback(null, "");
    });
  });

  document.querySelectorAll(".h-wd-preset").forEach((btn) => {
    btn.addEventListener("click", () => {
      beep(820, 0.04);
      document.getElementById("hWithdrawAmt").value = btn.dataset.amt;
    });
  });

  document.getElementById("holderRefreshBalBtn").addEventListener("click", async () => {
    try {
      const data = await api("/api/atm/balance-inquiry", { method: "POST" });
      state.account = data.account;
      state.lastReceipt = data.receipt;
      playSuccessChime();
      setConcierge("happy", "BALANCE ENQUIRY", `Balance verified for ${data.account.holder_name}: ${fmtMoney(data.account.balance_cents)}.`);
      setHolderFeedback("success", `Balance Enquiry complete: ${fmtMoney(data.account.balance_cents)} (Ref: ${data.receipt.tx_ref})`);
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      setHolderFeedback("error", err.message);
    }
  });

  document.getElementById("hWithdrawBtn").addEventListener("click", async () => {
    const amt = Number(document.getElementById("hWithdrawAmt").value);
    if (!Number.isFinite(amt) || amt <= 0) {
      setHolderFeedback("error", "Enter a valid amount in multiples of $10.");
      return;
    }
    try {
      const data = await api("/api/atm/withdraw", {
        method: "POST",
        body: JSON.stringify({ amount_cents: Math.round(amt * 100), fast_cash: false })
      });
      state.account = data.account;
      state.cassette = data.cassette;
      state.lastReceipt = data.receipt;
      const bills = Object.entries(data.dispensed).filter(([, c]) => c > 0).map(([d, c]) => `$${d}×${c}`).join(", ");
      playSuccessChime();
      setConcierge("happy", "WITHDRAWAL DONE", `Withdrew ${fmtMoney(data.receipt.amount_cents)} (${bills}).`);
      setHolderFeedback("success", `Withdrew ${fmtMoney(data.receipt.amount_cents)} — Bills: ${bills}.`);
      document.getElementById("hWithdrawAmt").value = "";
      renderCassetteMonitor();
      await refreshHealthAndWallet();
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      setConcierge("alert", "WITHDRAWAL FAILED", err.message);
      setHolderFeedback("error", err.message);
    }
  });

  document.getElementById("hDepositBtn").addEventListener("click", async () => {
    const b100 = Number(document.getElementById("hDep100").value || 0);
    const b50 = Number(document.getElementById("hDep50").value || 0);
    const b20 = Number(document.getElementById("hDep20").value || 0);
    const b10 = Number(document.getElementById("hDep10").value || 0);
    try {
      const data = await api("/api/atm/deposit", {
        method: "POST",
        body: JSON.stringify({ bill_100: b100, bill_50: b50, bill_20: b20, bill_10: b10 })
      });
      state.account = data.account;
      state.cassette = data.cassette;
      state.lastReceipt = data.receipt;
      ["hDep100", "hDep50", "hDep20", "hDep10"].forEach((id) => document.getElementById(id).value = "0");
      playSuccessChime();
      setConcierge("happy", "DEPOSIT CREDITED", `Deposited ${fmtMoney(data.receipt.amount_cents)} into your account.`);
      setHolderFeedback("success", `Deposited ${fmtMoney(data.receipt.amount_cents)} (Ref: ${data.receipt.tx_ref}).`);
      renderCassetteMonitor();
      await refreshHealthAndWallet();
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      setHolderFeedback("error", err.message);
    }
  });

  document.getElementById("hTransferBtn").addEventListener("click", async () => {
    const target = document.getElementById("hTransferTarget").value.trim();
    const amt = Number(document.getElementById("hTransferAmt").value);
    const note = document.getElementById("hTransferNote").value.trim();
    if (!target || !Number.isFinite(amt) || amt <= 0) {
      setHolderFeedback("error", "Enter recipient account number and a positive amount.");
      return;
    }
    try {
      const data = await api("/api/atm/transfer", {
        method: "POST",
        body: JSON.stringify({ target_account: target, amount_cents: Math.round(amt * 100), note })
      });
      state.account = data.account;
      state.lastReceipt = data.receipt;
      document.getElementById("hTransferTarget").value = "";
      document.getElementById("hTransferAmt").value = "";
      document.getElementById("hTransferNote").value = "";
      playSuccessChime();
      setConcierge("happy", "TRANSFER COMPLETE", `Sent ${fmtMoney(data.receipt.amount_cents)} to account ${target}.`);
      setHolderFeedback("success", `Transferred ${fmtMoney(data.receipt.amount_cents)} to ${target}.`);
      await refreshHealthAndWallet();
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      setHolderFeedback("error", err.message);
    }
  });

  document.getElementById("hChangePinBtn").addEventListener("click", async () => {
    const oldPin = document.getElementById("hPinOld").value.trim();
    const newPin = document.getElementById("hPinNew").value.trim();
    const conf = document.getElementById("hPinConf").value.trim();
    if (newPin !== conf) {
      setHolderFeedback("error", "New PIN and confirmation do not match.");
      return;
    }
    try {
      const data = await api("/api/atm/change-pin", {
        method: "POST",
        body: JSON.stringify({ old_pin: oldPin, new_pin: newPin })
      });
      state.lastReceipt = data.receipt;
      KNOWN_DEMO_PINS[state.account.card_number] = newPin;
      ["hPinOld", "hPinNew", "hPinConf"].forEach((id) => document.getElementById(id).value = "");
      playSuccessChime();
      setConcierge("happy", "PIN UPDATED", "Your 4-digit PIN has been changed securely.");
      setHolderFeedback("success", "Security PIN updated successfully.");
      renderWallet();
      renderHolderPortal();
    } catch (err) {
      playErrorTone();
      setHolderFeedback("error", err.message);
    }
  });

  document.getElementById("hRefreshTxBtn").addEventListener("click", refreshHolderTransactions);
  document.getElementById("hDownloadReceiptBtn").addEventListener("click", downloadLastReceipt);
  document.getElementById("printReceiptBtn").addEventListener("click", downloadLastReceipt);

  /* ---------------- Admin Portal ---------------- */

  function renderAdminProfileUI(p) {
    if (!p) return;
    state.adminProfile = p;
    document.getElementById("adminAvatarInitials").textContent = initialsOf(p.admin_name);
    document.getElementById("adminDisplayName").textContent = p.admin_name;
    document.getElementById("adminDisplayPosition").textContent = p.position;
    document.getElementById("adminDisplayLocation").textContent = `Vill: ${p.vill || "—"} • Dist: ${p.dist || "—"} • State: ${p.state || "—"}`;
    document.getElementById("admProfName").value = p.admin_name || "";
    document.getElementById("admProfPosition").value = p.position || "";
    document.getElementById("admProfVill").value = p.vill || "";
    document.getElementById("admProfDist").value = p.dist || "";
    document.getElementById("admProfState").value = p.state || "";
    document.getElementById("admProfPhone").value = p.phone || "";
    document.getElementById("admProfEmail").value = p.email || "";
    document.getElementById("admProfUpdated").textContent = p.updated_at ? `Last saved: ${p.updated_at}` : "";
  }

  async function loadAdminOverview() {
    const data = await api("/api/admin/overview", {
      headers: { "X-Admin-Pin": state.adminPin }
    });
    state.cassette = data.cassette;
    state.adminAccounts = data.accounts || [];
    renderAdminProfileUI(data.admin_profile);
    renderCassetteMonitor();
    await refreshHealthAndWallet();

    const accTbody = document.querySelector("#adminAccountsTable tbody");
    accTbody.innerHTML = state.adminAccounts.map((a) => `
      <tr>
        <td>
          <strong>${escHtml(a.holder_name)}</strong>
        </td>
        <td>
          <code>${escHtml(a.card_number)}</code><br/>
          <span class="muted">Acc #${escHtml(a.account_number)}</span>
        </td>
        <td>${escHtml(a.account_type)}</td>
        <td>
          ${escHtml(a.phone || "—")}<br/>
          <span class="muted">${escHtml(a.email || "—")}</span>
        </td>
        <td>${escHtml([a.vill, a.dist, a.state].filter(Boolean).join(", ") || "—")}</td>
        <td><strong>${fmtMoney(a.balance_cents)}</strong></td>
        <td>${fmtMoney(a.daily_limit_cents)}</td>
        <td>${a.is_locked ? `<span style="color:#f87171;">LOCKED</span>` : `<span style="color:#4ade80;">ACTIVE</span>`}</td>
        <td>
          <div style="display:flex;gap:6px;flex-wrap:wrap;">
            <button class="btn-small edit-holder-btn" data-id="${a.id}" type="button">Edit All</button>
            ${a.is_locked ? `<button class="btn-small unlock-btn" data-card="${escHtml(a.card_number)}" type="button">Unlock</button>` : ""}
          </div>
        </td>
      </tr>
    `).join("");

    accTbody.querySelectorAll(".edit-holder-btn").forEach((btn) => {
      btn.addEventListener("click", () => openEditHolderModal(Number(btn.dataset.id)));
    });

    accTbody.querySelectorAll(".unlock-btn").forEach((btn) => {
      btn.addEventListener("click", async () => {
        await api("/api/admin/unlock-card", {
          method: "POST",
          headers: { "X-Admin-Pin": state.adminPin },
          body: JSON.stringify({ card_number: btn.dataset.card })
        });
        playSuccessChime();
        setConcierge("happy", "CARD UNLOCKED", `Card ${btn.dataset.card} has been unlocked.`);
        await loadAdminOverview();
      });
    });

    const txTbody = document.querySelector("#adminTxTable tbody");
    txTbody.innerHTML = (data.transactions || []).map((t) => `
      <tr>
        <td><code>${escHtml(t.tx_ref)}</code></td>
        <td>${escHtml(t.created_at)}</td>
        <td>${escHtml(t.holder_name || "")}</td>
        <td>${escHtml(t.tx_type)}</td>
        <td>${fmtMoney(t.amount_cents)}</td>
        <td>${fmtMoney(t.balance_after_cents)}</td>
        <td>${escHtml(t.note)}</td>
      </tr>
    `).join("");
  }

  document.getElementById("adminPortalLoginBtn").addEventListener("click", async () => {
    const pin = document.getElementById("adminPortalPinInput").value.trim();
    const errEl = document.getElementById("adminPortalAuthErr");
    errEl.classList.add("hidden");
    state.adminPin = pin;
    try {
      await loadAdminOverview();
      document.getElementById("adminPortalAuthBox").classList.add("hidden");
      document.getElementById("adminPortalBody").classList.remove("hidden");
      playSuccessChime();
      setConcierge("happy", "ADMIN ACCESS GRANTED", "Welcome to the Branch & ATM Admin Portal. You have full access to accounts, admin details, and cash cassettes.");
    } catch (err) {
      state.adminPin = null;
      errEl.textContent = err.message;
      errEl.classList.remove("hidden");
      playErrorTone();
      setConcierge("alert", "ACCESS DENIED", err.message);
    }
  });

  document.getElementById("adminLockBtn").addEventListener("click", () => {
    state.adminPin = null;
    document.getElementById("adminPortalPinInput").value = "";
    document.getElementById("adminPortalBody").classList.add("hidden");
    document.getElementById("adminPortalAuthBox").classList.remove("hidden");
    setConcierge("normal", "ADMIN LOCKED", "Admin Portal session locked.");
  });

  document.getElementById("adminRefreshBtn").addEventListener("click", () => {
    beep(860, 0.04);
    loadAdminOverview().catch(() => {});
  });

  document.getElementById("saveAdminProfileBtn").addEventListener("click", async () => {
    const fb = document.getElementById("adminProfileFeedback");
    fb.classList.add("hidden");
    try {
      const data = await api("/api/admin/profile", {
        method: "POST",
        headers: { "X-Admin-Pin": state.adminPin },
        body: JSON.stringify({
          admin_name: document.getElementById("admProfName").value.trim(),
          position: document.getElementById("admProfPosition").value.trim(),
          vill: document.getElementById("admProfVill").value.trim(),
          dist: document.getElementById("admProfDist").value.trim(),
          state: document.getElementById("admProfState").value.trim(),
          phone: document.getElementById("admProfPhone").value.trim(),
          email: document.getElementById("admProfEmail").value.trim()
        })
      });
      renderAdminProfileUI(data.admin_profile);
      playSuccessChime();
      fb.className = "crt-msg success";
      fb.textContent = "Admin details (Position, Vill, Dist, State) saved to SQLite!";
      fb.classList.remove("hidden");
      setConcierge("happy", "ADMIN UPDATED", `Saved profile for ${data.admin_profile.admin_name} (${data.admin_profile.position}).`);
    } catch (err) {
      playErrorTone();
      fb.className = "crt-msg error";
      fb.textContent = err.message;
      fb.classList.remove("hidden");
    }
  });

  document.getElementById("adminCreateAccBtn").addEventListener("click", async () => {
    const fb = document.getElementById("adminCreateFeedback");
    fb.classList.add("hidden");
    try {
      const card = document.getElementById("newCardNumber").value.trim();
      const pin = document.getElementById("newPin").value.trim();
      const data = await api("/api/admin/create-account", {
        method: "POST",
        headers: { "X-Admin-Pin": state.adminPin },
        body: JSON.stringify({
          holder_name: document.getElementById("newHolderName").value.trim(),
          account_type: document.getElementById("newAccountType").value,
          card_number: card,
          account_number: document.getElementById("newAccountNumber").value.trim(),
          phone: document.getElementById("newHolderPhone").value.trim(),
          email: document.getElementById("newHolderEmail").value.trim(),
          vill: document.getElementById("newHolderVill").value.trim(),
          dist: document.getElementById("newHolderDist").value.trim(),
          state: document.getElementById("newHolderState").value.trim(),
          pin,
          balance_cents: Math.round(Number(document.getElementById("newBalance").value || 0) * 100),
          daily_limit_cents: Math.round(Number(document.getElementById("newDailyLimit").value || 1500) * 100)
        })
      });
      KNOWN_DEMO_PINS[card] = pin;
      ["newHolderName", "newCardNumber", "newAccountNumber", "newHolderPhone", "newHolderEmail",
       "newHolderVill", "newHolderDist", "newHolderState", "newPin"].forEach((id) => {
        document.getElementById(id).value = "";
      });
      playSuccessChime();
      fb.className = "crt-msg success";
      fb.textContent = `Opened account #${data.account.account_number} for ${data.account.holder_name}!`;
      fb.classList.remove("hidden");
      setConcierge("happy", "NEW ACCOUNT OPENED", `Issued ATM card & account #${data.account.account_number} for ${data.account.holder_name}.`);
      await loadAdminOverview();
    } catch (err) {
      playErrorTone();
      fb.className = "crt-msg error";
      fb.textContent = err.message;
      fb.classList.remove("hidden");
    }
  });

  document.getElementById("adminRefillBtn").addEventListener("click", async () => {
    try {
      await api("/api/admin/refill", {
        method: "POST",
        headers: { "X-Admin-Pin": state.adminPin },
        body: JSON.stringify({
          bill_100: Number(document.getElementById("refill100").value || 0),
          bill_50: Number(document.getElementById("refill50").value || 0),
          bill_20: Number(document.getElementById("refill20").value || 0),
          bill_10: Number(document.getElementById("refill10").value || 0)
        })
      });
      playSuccessChime();
      setConcierge("happy", "CASSETTES REFILLED", "ATM cash cassettes have been replenished in SQLite.");
      await loadAdminOverview();
    } catch (err) {
      playErrorTone();
      alert(err.message);
    }
  });

  /* ---------------- Edit Account Holder Modal ---------------- */

  const editModal = document.getElementById("editHolderModal");

  function openEditHolderModal(accId) {
    const acc = state.adminAccounts.find((a) => a.id === accId);
    if (!acc) return;
    document.getElementById("editAccId").value = String(acc.id);
    document.getElementById("editHolderSubtitle").textContent = `Card ${acc.card_number} • Account #${acc.account_number}`;
    document.getElementById("editHolderName").value = acc.holder_name || "";
    document.getElementById("editAccountType").value = acc.account_type || "Savings";
    document.getElementById("editPhone").value = acc.phone || "";
    document.getElementById("editEmail").value = acc.email || "";
    document.getElementById("editVill").value = acc.vill || "";
    document.getElementById("editDist").value = acc.dist || "";
    document.getElementById("editState").value = acc.state || "";
    document.getElementById("editBalance").value = (Number(acc.balance_cents) / 100).toFixed(2);
    document.getElementById("editDailyLimit").value = (Number(acc.daily_limit_cents) / 100).toFixed(0);
    document.getElementById("editIsLocked").value = acc.is_locked ? "true" : "false";
    document.getElementById("editNewPin").value = "";
    document.getElementById("editHolderError").classList.add("hidden");
    editModal.classList.remove("hidden");
  }

  function closeEditHolderModal() {
    editModal.classList.add("hidden");
  }

  document.getElementById("closeEditHolderBtn").addEventListener("click", closeEditHolderModal);
  document.getElementById("cancelEditHolderBtn").addEventListener("click", closeEditHolderModal);

  document.getElementById("saveEditHolderBtn").addEventListener("click", async () => {
    const errEl = document.getElementById("editHolderError");
    errEl.classList.add("hidden");
    const accId = Number(document.getElementById("editAccId").value);
    const newPin = document.getElementById("editNewPin").value.trim();

    try {
      const data = await api("/api/admin/update-account", {
        method: "POST",
        headers: { "X-Admin-Pin": state.adminPin },
        body: JSON.stringify({
          account_id: accId,
          holder_name: document.getElementById("editHolderName").value.trim(),
          account_type: document.getElementById("editAccountType").value,
          phone: document.getElementById("editPhone").value.trim(),
          email: document.getElementById("editEmail").value.trim(),
          vill: document.getElementById("editVill").value.trim(),
          dist: document.getElementById("editDist").value.trim(),
          state: document.getElementById("editState").value.trim(),
          balance_cents: Math.round(Number(document.getElementById("editBalance").value || 0) * 100),
          daily_limit_cents: Math.round(Number(document.getElementById("editDailyLimit").value || 1500) * 100),
          is_locked: document.getElementById("editIsLocked").value === "true",
          new_pin: newPin
        })
      });
      if (newPin && data.account) {
        KNOWN_DEMO_PINS[data.account.card_number] = newPin;
      }
      if (state.account && state.account.id === accId) {
        state.account = data.account;
      }
      playSuccessChime();
      closeEditHolderModal();
      setConcierge("happy", "HOLDER UPDATED", `All details for ${data.account.holder_name} have been updated in SQLite.`);
      await loadAdminOverview();
    } catch (err) {
      playErrorTone();
      errEl.textContent = err.message;
      errEl.classList.remove("hidden");
    }
  });

  /* ---------------- Keypad & Physical Keyboard Wiring ---------------- */

  function handleKeypadDigit(digit) {
    if (state.activeView !== "atm") return;
    beep(980, 0.045);
    if (state.screen === "welcome") {
      if (state.cardInputBuffer.length < 16) {
        state.cardInputBuffer += digit;
        renderScreen();
      }
    } else if (state.screen === "pin") {
      if (state.pinBuffer.length < 4) {
        state.pinBuffer += digit;
        renderScreen();
      }
    } else if (state.screen === "withdraw") {
      if (state.withdrawBuffer.length < 6) {
        state.withdrawBuffer += digit;
        renderScreen();
      }
    }
  }

  function handleKeypadFn(fn) {
    if (state.activeView !== "atm") return;
    beep(740, 0.055);
    if (fn === "CLEAR") {
      if (state.screen === "welcome") { state.cardInputBuffer = ""; renderScreen(); }
      else if (state.screen === "pin") { state.pinBuffer = ""; renderScreen(); }
      else if (state.screen === "withdraw") { state.withdrawBuffer = ""; renderScreen(); }
    } else if (fn === "CANCEL") {
      if (state.insertedCardNumber) ejectCard();
      else { state.cardInputBuffer = ""; setScreen("welcome"); }
    } else if (fn === "MENU") {
      if (state.sessionToken) setScreen("menu");
    } else if (fn === "ENTER") {
      if (state.screen === "welcome") insertCard(state.cardInputBuffer);
      else if (state.screen === "pin") submitPin();
      else if (state.screen === "withdraw") doWithdraw(state.withdrawBuffer, false);
    }
  }

  document.querySelectorAll(".num-key[data-digit]").forEach((btn) => {
    btn.addEventListener("click", () => handleKeypadDigit(btn.dataset.digit));
  });
  document.querySelectorAll(".fn-key[data-fn]").forEach((btn) => {
    btn.addEventListener("click", () => handleKeypadFn(btn.dataset.fn));
  });
  document.querySelectorAll(".softkey").forEach((btn) => {
    btn.addEventListener("click", () => {
      const fn = state.softKeyHandlers[btn.dataset.key];
      if (fn) fn();
    });
  });

  document.addEventListener("keydown", (e) => {
    if (state.activeView !== "atm") return;
    const activeTag = document.activeElement ? document.activeElement.tagName : "";
    if (activeTag === "INPUT" || activeTag === "SELECT") {
      if (e.key === "Enter" && state.screen === "welcome") {
        insertCard(state.cardInputBuffer);
      }
      return;
    }
    if (/^[0-9]$/.test(e.key)) handleKeypadDigit(e.key);
    else if (e.key === "Enter") handleKeypadFn("ENTER");
    else if (e.key === "Backspace") {
      if (state.screen === "pin" && state.pinBuffer.length) {
        state.pinBuffer = state.pinBuffer.slice(0, -1);
        renderScreen();
      } else if (state.screen === "withdraw" && state.withdrawBuffer.length) {
        state.withdrawBuffer = state.withdrawBuffer.slice(0, -1);
        renderScreen();
      }
    } else if (e.key === "Escape") handleKeypadFn("CANCEL");
  });

  /* ---------------- Sound & Clock ---------------- */

  document.getElementById("soundToggleBtn").addEventListener("click", (e) => {
    state.soundEnabled = !state.soundEnabled;
    e.currentTarget.textContent = state.soundEnabled ? "🔊 Sound: ON" : "🔇 Sound: OFF";
    if (state.soundEnabled) beep(880, 0.05);
  });

  function updateClock() {
    const el = document.getElementById("screenClock");
    if (el) el.textContent = new Date().toLocaleTimeString();
  }
  setInterval(updateClock, 1000);
  updateClock();

  /* Boot */
  renderScreen();
  renderReceiptPaper();
  updateHardwareSlots();
  refreshHealthAndWallet();
})();
