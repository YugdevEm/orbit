package com.yugdev.orbit.ui

import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import androidx.recyclerview.widget.RecyclerView
import com.yugdev.orbit.capture.LogEntry
import com.yugdev.orbit.databinding.ItemLogBinding

class LogAdapter : RecyclerView.Adapter<LogAdapter.Holder>() {

    private val items = mutableListOf<LogEntry>()

    fun submit(newItems: List<LogEntry>) {
        items.clear()
        items.addAll(newItems)
        notifyDataSetChanged()
    }

    override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): Holder {
        val binding = ItemLogBinding.inflate(
            LayoutInflater.from(parent.context),
            parent,
            false
        )
        return Holder(binding)
    }

    override fun onBindViewHolder(holder: Holder, position: Int) {
        holder.bind(items[position])
    }

    override fun getItemCount(): Int = items.size

    class Holder(
        private val binding: ItemLogBinding
    ) : RecyclerView.ViewHolder(binding.root) {

        fun bind(item: LogEntry) {
            binding.tvTime.text = item.time
            binding.tvPkg.text = item.pkg
            binding.tvTitle.text = when {
                item.title.isNotBlank() -> item.title
                item.event != null -> item.event
                else -> "(no title)"
            }
            binding.tvText.text = item.text
            binding.tvText.visibility = if (item.text.isBlank()) View.GONE else View.VISIBLE

            binding.tvIcon.text = if (item.iconHash.isBlank()) "" else "icon ${item.iconHash}"
            binding.tvIcon.visibility =
                if (item.iconHash.isBlank()) View.GONE else View.VISIBLE
        }
    }
}
