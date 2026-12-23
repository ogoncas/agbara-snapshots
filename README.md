# Agbara Snapshots

Gerenciador gráfico de snapshots Btrfs (C17 + GTK3).

Versão 1.2.0 · Desenvolvedor: Mateus Calixto · Licença: GPL-3.0-or-later (ver `LICENSE`)

## Compilar e instalar (Debian Sid)

    sudo apt install build-essential pkg-config libgtk-3-dev libbtrfsutil-dev \
                     btrfs-progs polkitd pkexec
    make
    make check
    sudo make install

É preciso um agente polkit ativo na sessão (no XFCE: `xfce-polkit`,
`mate-polkit` ou similar) para a janela de senha aparecer.

`sudo make integration` testa o helper em imagens Btrfs temporárias (loop),
sem tocar no disco do sistema.

## Gerar o pacote .deb

    sudo apt install build-essential debhelper pkg-config libgtk-3-dev libbtrfsutil-dev
    dpkg-buildpackage -us -uc -b
    sudo apt install ../agbara-snapshots_*_amd64.deb

Ao atualizar, mude a versão em `src/common.h` (`AGBARA_VERSION`) e acrescente
uma entrada em `debian/changelog` (ex.: `dch -v 1.2.0`, do pacote `devscripts`).
Ajuste também a versão citada neste README.

## Arquitetura

| Arquivo | Papel | Roda como |
|---|---|---|
| `src/main.c`, `ui.c`, `dialogs.c` | interface GTK3 | usuário |
| `src/btrfs_ops.c` | chama o helper (GSubprocess + pkexec) | usuário |
| `src/helper.c` | validação, montagem do topo, listagem | root |
| `src/helper_ops.c` | criar, excluir, proteger, restaurar, medir | root |
| `src/helper_transfer.c` | send/receive com progresso e cancelamento | root |
| `src/helper_auto.c` | snapshot automático do APT | root |
| `src/boot.c` | copia e restaura `/boot`, roda `update-grub` | root |
| `src/common.c` | validação, serialização, retenção | ambos |

A listagem usa `libbtrfsutil`; snapshot, delete, send, receive, du e usage usam
o `btrfs` por vetor de argumentos, sem shell. O helper monta o topo do sistema
de arquivos (`subvolid=5`) num mount namespace privado, que some ao terminar.
Ele só aceita subvolumes que ele mesmo listou.

## Layout esperado

    subvolid=5
    ├── @              /      (rootflags=subvol=@)
    ├── @home          /home  (subvol=@home no fstab)
    └── @snapshots     criado no primeiro uso
        ├── .agbara-meta/<uuid>.ini   nome de origem, etiqueta, proteção
        └── <snapshots>

Os nomes `@` e `@home` são detectados, não fixos. Se `/` estiver direto no
subvolid=5, listar e criar funcionam, mas restaurar fica desativado.

## Como a restauração funciona

1. Cria uma cópia gravável do snapshot.
2. Troca essa cópia com `@` usando `renameat2(RENAME_EXCHANGE)` (atômico).
3. Guarda o estado anterior como `pre-rollback-…`, protegido.
4. Move para o novo `@` os subvolumes aninhados (ex.: `@/var/lib/machines`).
5. Vale após reiniciar. Para desfazer, restaure o `pre-rollback-…`.

Recusas: boot por `subvolid=`, origem diferente do destino, restauração já
pendente.

## /boot separado (padrão da Agbara)

O `/boot` não faz parte do snapshot, então:

- ao criar um snapshot de `/`, `vmlinuz-*`, `initrd.img-*`, `config-*` e
  `System.map-*` são copiados para `@snapshots/.agbara-boot/<uuid>/`
  (arquivos idênticos viram hardlinks e não ocupam espaço duas vezes);
- ao restaurar, os kernels sem módulos no snapshot saem de `/boot`, os salvos
  voltam e o `update-grub` roda em chroot no `@` restaurado;
- o `/boot` anterior fica salvo com a pré-restauração, então dá para desfazer;
- se o `update-grub` falhar, subvolume, kernels e menu são revertidos;
- snapshots sem cópia (criados por fora ou importados de backup) só são
  restaurados se algum kernel atual de `/boot` tiver módulos neles.

Evite desligar o computador durante a restauração: a troca de `@` é atômica,
mas a atualização de `/boot` não é.

## Iniciar um snapshot pelo GRUB

No menu de boot, **Snapshots do sistema** lista os 20 snapshots de `/` mais recentes.

- O snapshot inicia somente leitura, com uma camada em memória: o que for
  alterado em `/` some ao reiniciar, e o `/boot` fica somente leitura.
- `/home`, `/var/log` e `/var/cache` são os **atuais**, com escrita normal.
- Para tornar definitivo, abra o Agbara Snapshots nessa sessão, restaure o
  snapshot e reinicie.
- Não instale nem atualize programas nessa sessão.
- Com LUKS, o GRUB não lê a raiz: só aparecem snapshots cujo kernel ainda está
  em `/boot`.
- Só aparecem snapshots que tenham um initramfs com o suporte (criado nesta
  versão ou que use um kernel ainda instalado).

O menu é atualizado ao criar, excluir, importar ou restaurar, e a cada
`update-grub`.

## Recuperação por live USB

Se o disco usa LUKS, abra-o antes com `cryptsetup open`.

    mount -o subvolid=5 /dev/RAIZ /mnt
    mv /mnt/@ /mnt/@quebrado
    btrfs subvolume snapshot /mnt/@snapshots/NOME /mnt/@
    U=$(btrfs subvolume show /mnt/@snapshots/NOME | awk '$1=="UUID:"{print $2}')
    mkdir -p /target && mount -o subvol=@ /dev/RAIZ /target
    mount /dev/BOOT /target/boot
    mount /dev/ESP /target/boot/efi        # só em UEFI
    cp /mnt/@snapshots/.agbara-boot/$U/* /target/boot/
    for d in dev proc sys run; do mount --rbind /$d /target/$d; done
    chroot /target update-grub

## Snapshot automático (APT)

`/etc/apt/apt.conf.d/80agbara-snapshots` cria um snapshot de `/` antes de o
`dpkg` alterar pacotes: `apt`, `apt-get`, xfce-store, `.deb` e
atualizações automáticas. Ajustes em `/etc/agbara-snapshots.conf`
(`enabled`, `keep`, `min_interval`, `min_free`).

- Falhas no snapshot geram um aviso e **não** impedem o APT.
- Exceção: com uma restauração aguardando reinício, o APT é interrompido,
  porque as mudanças seriam perdidas.
- Em chroot (instalador, live-build) e fora do Btrfs o gancho não faz nada.

## Limitações

- Atualizações só de Flatpak não passam pelo APT e não geram snapshot.
- Não há snapshot por horário (timer).
- Retenção é manual e considera só snapshots criados pelo programa.
- O envio de backup não leva a cópia de `/boot`.
- "Calcular espaço" não conta as cópias de `/boot`.
- Snapshot não é backup: use "Enviar backup" para outro disco Btrfs.
- O envio escolhe sozinho o pai incremental; mantenha o último snapshot enviado.
- Snapshots não incluem o conteúdo de subvolumes aninhados.
- Só uma operação privilegiada roda por vez.
