'use strict';

const limite = 50;
let desdeId = 0;
let muestras = [];
let consultando = false;
const hora = ts => ts > 0 ? new Date(ts * 1000).toLocaleString('es-CO') : 'Sin hora';

function tabla(id, filas, mensaje) {
  const destino = document.getElementById(id);
  const fragmento = document.createDocumentFragment();
  const columnas = destino.closest('table').tHead.rows[0].cells.length;
  for (const valores of filas.length ? filas : [[mensaje]]) {
    const fila = document.createElement('tr');
    for (const valor of valores) {
      const celda = document.createElement('td');
      celda.textContent = valor ?? '—';
      if (!filas.length) celda.colSpan = columnas;
      fila.append(celda);
    }
    fragmento.append(fila);
  }
  destino.replaceChildren(fragmento);
}

function grafica() {
  const canvas = document.getElementById('grafica');
  const ctx = canvas.getContext('2d');
  const ancho = canvas.clientWidth;
  const alto = canvas.clientHeight;
  if (!ctx || ancho < 100 || alto < 50) return;
  const escala = window.devicePixelRatio || 1;
  canvas.width = Math.round(ancho * escala);
  canvas.height = Math.round(alto * escala);
  ctx.setTransform(escala, 0, 0, escala, 0, 0);
  ctx.fillStyle = '#506174';
  ctx.font = '12px system-ui, sans-serif';
  const serie = muestras.filter(m => m.ts_origen > 0).reverse();
  const campos = [['temp_c', '#b44633'], ['temp_amb_c', '#166d9d']];
  const valores = serie.flatMap(m => campos.map(([campo]) => m[campo])).filter(Number.isFinite);
  if (!valores.length) {
    ctx.fillText('Sin temperaturas con hora válida', 20, 30);
    return;
  }
  const min = Math.min(...valores) - 1;
  const max = Math.max(...valores) + 1;
  const inicio = serie[0].ts_origen;
  const fin = serie.at(-1).ts_origen;
  const izquierda = 61;
  const derecha = ancho - 12;
  const base = alto - 29;
  const x = t => izquierda + (derecha - izquierda) * (t - inicio) / Math.max(1, fin - inicio);
  const y = v => base - (base - 23) * (v - min) / (max - min);
  ctx.strokeStyle = '#dce4ec';
  for (let nivel = 0; nivel <= 4; nivel++) {
    const valor = min + (max - min) * nivel / 4;
    const py = y(valor);
    ctx.beginPath();
    ctx.moveTo(izquierda, py);
    ctx.lineTo(derecha, py);
    ctx.stroke();
    ctx.fillText(valor.toFixed(1) + ' °C', 3, py + 4);
  }
  const horaEje = t => new Date(t * 1000).toLocaleTimeString('es-CO', {hour12: false});
  ctx.fillText(horaEje(inicio), izquierda, alto - 8);
  if (fin !== inicio) ctx.fillText(horaEje(fin), derecha - ctx.measureText(horaEje(fin)).width, alto - 8);
  for (const [campo, color] of campos) {
    ctx.strokeStyle = color;
    ctx.fillStyle = color;
    ctx.lineWidth = 2;
    ctx.beginPath();
    let conectada = false;
    for (const muestra of serie) {
      const valor = muestra[campo];
      if (!Number.isFinite(valor)) {
        conectada = false;
        continue;
      }
      const px = x(muestra.ts_origen);
      const py = y(valor);
      if (conectada) ctx.lineTo(px, py);
      else ctx.moveTo(px, py);
      ctx.fillRect(px - 1.5, py - 1.5, 3, 3);
      conectada = true;
    }
    ctx.stroke();
  }
}

async function actualizar() {
  if (consultando) return;
  consultando = true;
  const estado = document.getElementById('estado-web');
  const abort = new AbortController();
  const timeout = setTimeout(() => abort.abort(), 4000);
  try {
    const respuesta = await fetch('/api/datos?desde_id=' + desdeId,
                                  {cache: 'no-store', signal: abort.signal});
    if (!respuesta.ok) throw new Error('API no disponible');
    const datos = await respuesta.json();
    const recientes = new Map(muestras.map(m => [m.id, m]));
    for (const muestra of datos.muestras) recientes.set(muestra.id, muestra);
    muestras = [...recientes.values()].sort((a, b) =>
      (b.ts_origen || b.ts_recepcion) - (a.ts_origen || a.ts_recepcion) || b.id - a.id).slice(0, limite);
    desdeId = datos.siguiente_id;
    tabla('muestras', muestras.map(m => [hora(m.ts_origen), m.seq, m.estado,
          m.temp_c, m.temp_amb_c, m.humedad_pct, m.presion_hpa]), 'Esperando muestras');
    tabla('eventos', datos.eventos.map(e => [hora(e.ts_origen), e.evento, e.estado, e.temp_c]),
          'Sin eventos');
    grafica();
    document.getElementById('panel').innerHTML = datos.panel;
    const cola = datos.nube;
    document.getElementById('cola-nube').textContent = cola.pendientes + ' pendientes de publicar' +
      ' · ' + cola.sin_hora + ' sin hora de origen · ' + cola.conflictos + ' conflictos';
    estado.textContent = 'Servidor disponible';
    estado.className = 'on';
    document.getElementById('ultima-actualizacion').textContent =
      'Última actualización ' + new Date().toLocaleTimeString('es-CO');
  } catch {
    estado.textContent = 'Sin conexión con el servidor o la base. Reintentando…';
    estado.className = 'off';
    const banner = document.querySelector('.status-banner.live');
    if (banner) {
      banner.classList.replace('live', 'previous');
      banner.querySelector('.sample-kind').textContent = 'Última muestra registrada';
      banner.querySelector('.sample-notice').textContent = 'La vigencia no se puede confirmar.';
    }
  } finally {
    clearTimeout(timeout);
    consultando = false;
  }
}

new ResizeObserver(grafica).observe(document.getElementById('grafica'));
actualizar();
setInterval(actualizar, 5000);
