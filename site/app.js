// The ghost of the logo, drawn with characters. Light runs over it in rings and the eyes follow the pointer.
const GHOST = new Path2D("M445.6 264A55.6 55.6 0 0 0 342 236.2L308.3 295A16.2 16.2 0 0 0 322.3 319.6H337C346 319.6 349.8 325 351.6 333L353.2 340A17 17 0 0 0 382 349.6L391 340.8C397 335 404 335 410.5 338.8L421.5 345.6A15.6 15.6 0 0 0 445.6 332Z");
const calm = matchMedia("(prefers-reduced-motion: reduce)").matches;

const canvas = document.querySelector(".ascii canvas");
if (canvas) {
	const ctx = canvas.getContext("2d"), probe = document.createElement("canvas").getContext("2d");
	const RAMP = " .:/>10";
	let cells = [], size = 14, scale = 1, left = 0, top = 0, look = [0, 0], blink = 1;

	const layout = () => {
		const { width, height } = canvas.getBoundingClientRect(), dpr = Math.min(devicePixelRatio || 1, 2);
		canvas.width = width * dpr;
		canvas.height = height * dpr;
		ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
		scale = Math.min(width / 172, height / 178);
		size = Math.max(8, Math.round(scale * 3.5));
		left = (width - 140 * scale) / 2 - 306 * scale;
		top = (height - 147 * scale) / 2 - 208.4 * scale;
		cells = [];
		const w = size * 0.62, h = size * 0.98;
		for (let y = h / 2; y < height; y += h)
			for (let x = w / 2; x < width; x += w) {
				const gx = (x - left) / scale, gy = (y - top) / scale;
				if (probe.isPointInPath(GHOST, gx, gy))
					cells.push([x, y, gx, gy, Math.random()]);
			}
	};
	const draw = now => {
		const t = now / 1000, { width, height } = canvas.getBoundingClientRect();
		ctx.clearRect(0, 0, width, height);
		ctx.font = `600 ${size}px Consolas, "Cascadia Mono", monospace`;
		ctx.textAlign = "center";
		ctx.textBaseline = "middle";
		ctx.fillStyle = "#fff";
		const arrive = calm ? 1 : Math.min(t / 1.6, 1);
		for (const [x, y, gx, gy, r] of cells) {
			if (r > arrive) continue;
			// Eyes are holes.
			let hole = false;
			for (const ex of [377.8, 418]) {
				const dx = (gx - ex - look[0] * 5) / 13.5, dy = (gy - 276.8 - look[1] * 5) / (20 * blink);
				hole ||= dx * dx + dy * dy < 1;
			}
			if (hole) continue;
			const d = Math.hypot(gx - 398, gy - 277);
			const wave = calm ? 0.8 : 0.5 + 0.5 * Math.sin(d * 0.085 - t * 1.7);
			const edge = Math.min(1, Math.max(0, 1.25 - d / 120));
			const v = Math.min(0.999, 0.18 + 0.82 * (0.62 * wave + 0.38 * edge) + (r - 0.5) * 0.12);
			ctx.fillText(RAMP[Math.max(1, Math.floor(v * RAMP.length))], x, y);
		}
	};
	let visible = true, last = 0;
	const loop = now => {
		if (visible && now - last > 40) {
			last = now;
			const p = now % 5200;
			blink = p < 180 ? Math.max(0.08, Math.abs(p - 90) / 90) : 1;
			draw(now);
		}
		requestAnimationFrame(loop);
	};
	addEventListener("pointermove", e => {
		const b = canvas.getBoundingClientRect();
		const x = (e.clientX - b.left - b.width / 2) / innerWidth, y = (e.clientY - b.top - b.height / 2) / innerHeight, l = Math.max(1, Math.hypot(x, y) * 2);
		look = [2 * x / l, 2 * y / l];
	}, { passive: true });
	new ResizeObserver(() => { layout(); if (calm) draw(9e3); }).observe(canvas);
	new IntersectionObserver(e => { visible = e[0].isIntersecting; }).observe(canvas);
	layout();
	calm ? draw(9e3) : requestAnimationFrame(loop);
}

// Samples per pixel: the same frame, longer in the oven.
const dial = document.querySelector("#spp");
if (dial) {
	const frames = [...document.querySelectorAll(".stage img")], label = document.querySelector("#spp-value"), text = document.querySelector("#spp-text");
	const show = () => {
		const i = Number(dial.value);
		frames.forEach((f, k) => f.classList.toggle("on", k === i));
		label.textContent = frames[i].dataset.value;
		text.textContent = frames[i].dataset.text;
		dial.setAttribute("aria-valuetext", frames[i].dataset.value);
	};
	dial.addEventListener("input", show);
	show();
}

document.querySelectorAll(".split").forEach(split => {
	const range = split.querySelector("input");
	range.addEventListener("input", () => split.style.setProperty("--at", range.value + "%"));
});

// One scene at a time, turned over with the arrows.
const reel = document.querySelector(".reel");
if (reel) {
	const slides = [...reel.querySelectorAll("figure")], count = reel.querySelector("output"), [back, next] = reel.querySelectorAll("button");
	let at = 0;
	const turn = by => {
		at = (at + by + slides.length) % slides.length;
		slides.forEach((s, i) => { s.hidden = i !== at; });
		slides[(at + 1) % slides.length].querySelectorAll("img").forEach(i => { i.loading = "eager"; });
		count.textContent = `${at + 1} / ${slides.length}`;
	};
	back.addEventListener("click", () => turn(-1));
	next.addEventListener("click", () => turn(1));
	turn(0);
}

const over = document.querySelector(".look .over");
if (over) {
	document.querySelectorAll(".pick button").forEach(b => b.addEventListener("click", () => {
		document.querySelectorAll(".pick button").forEach(o => o.setAttribute("aria-pressed", o === b));
		over.src = b.dataset.src;
		over.alt = b.dataset.alt;
	}));
}

document.querySelectorAll(".copy").forEach(b => b.addEventListener("click", async () => {
	try {
		await navigator.clipboard.writeText(b.parentElement.querySelector("pre").innerText.trim());
		b.textContent = "Copied";
	} catch {
		b.textContent = "Select and copy";
	}
	setTimeout(() => { b.textContent = "Copy"; }, 1600);
}));
