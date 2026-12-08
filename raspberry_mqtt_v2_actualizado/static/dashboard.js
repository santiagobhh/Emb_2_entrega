'use strict';

const limite = 50;
let desdeId = 0;
let muestras = [];
let consultando = false;
const hora = ts => ts > 0 ? new Date(ts * 1000).toLocaleString() : 'Sin hora';

function tabla(id, filas, mensaje) {
  const destino = document.getElementById(id);
  const fragmento = document.createDocumentFragment();
  for (const valores of filas.length ? filas : [[mensaje]]) {
    const fila = document.createElement('tr');
    for (const valor of valores) {
      const celda = document.createElement('td');
      celda.textContent = valor ?? '—';
      fila.append(celda);
    }
    fragmento.append(fila);
  }
  destino.replaceChildren(fragmento);
}

function grafica() {
  const canvas = document.getElementById('grafica');
  const ctx = canvas.getContext('2d');
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  ctx.fillStyle = '#eee';
  ctx.font = '14px sans-serif';
  const serie = muestras.filter(m => m.ts_origen > 0).reverse();
  const campos = [['temp_c', '#ff8398'], ['temp_amb_c', '#7ccee7']];
  const valores = serie.flatMap(m => campos.map(([campo]) => m[campo])).filter(Number.isFinite);
  if (!valores.length) {
    ctx.fillText('Sin temperaturas con hora válida', 20, 30);
    return;
  }
  const min = Math.min(...valores) - 1;
  const max = Math.max(...valores) + 1;
  const inicio = serie[0].ts_origen;
  const fin = serie.at(-1).ts_origen;
  const x = t => 65 + 700 * (t - inicio) / Math.max(1, fin - inicio);
  const y = v => 185 - 155 * (v - min) / (max - min);
  ctx.strokeStyle = '#626682';
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(65, 25);
  ctx.lineTo(65, 185);
  ctx.lineTo(766, 185);
  ctx.stroke();
  ctx.fillText(max.toFixed(1) + ' °C', 4, 30);
  ctx.fillText(min.toFixed(1) + ' °C', 4, 185);
  ctx.fillText(new Date(inicio * 1000).toLocaleTimeString(), 66, 216);
  if (fin !== inicio) ctx.fillText(new Date(fin * 1000).toLocaleTimeString(), 660, 216);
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
      ' · Última actualización ' + new Date().toLocaleTimeString();
  } catch {
    estado.textContent = 'Sin conexión con el servidor o la base. Reintentando…';
    estado.className = 'off';
  } finally {
    clearTimeout(timeout);
    consultando = false;
  }
}

function cmd(comando) {
  if (comando === 'START' && !confirm('START enciende la resistencia. ¿Continuar?')) return;
  fetch('/comando/' + comando, {method: 'POST'})
    .then(r => r.json())
    .then(d => alert(d.ok ? 'Enviado: ' + comando : 'Error: ' + d.error))
    .catch(() => alert('No se pudo contactar al servidor'));
}

actualizar();
setInterval(actualizar, 5000);
